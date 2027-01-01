/// Foreground BLE connection wrapper around flutter_blue_plus.
///
/// Holds at most one peripheral connection, persists the last paired
/// device's remote id, and auto-reconnects whenever the link drops or the
/// app is relaunched. Owns the chunk encoder/decoder and exposes
/// high-level send / command-stream APIs.
library;

import 'dart:async';
import 'dart:convert';
import 'dart:io' show Platform;
import 'dart:typed_data';

import 'package:flutter/services.dart' show PlatformException;
import 'package:flutter_blue_plus/flutter_blue_plus.dart';
import 'package:shared_preferences/shared_preferences.dart';

import '../bridge/foreground_bridge.dart';
import '../firmware/ble_ota.dart';
import '../firmware/ota_info.dart';
import '../firmware/recovery.dart';
import 'bike_battery.dart';
import 'fw_prompt.dart';
import 'messages.dart';
import 'protocol.dart';
import 'reconnect_backoff.dart';
import 'link_guard.dart';
import 'bridge_lanes.dart';
import 'compact_cover.dart';
import '../log/app_log.dart';
import 'uuids.dart';

enum BleConnState { idle, scanning, connecting, connected, disconnected }

class BleService {
  BleService._();
  static final BleService instance = BleService._();

  static const _prefSavedId = 'ble_saved_remote_id_v1';

  final _stateCtrl = StreamController<BleConnState>.broadcast();
  final _cmdCtrl = StreamController<InboundCommand>.broadcast();
  final _encoder = ChunkedEncoder();
  final _guard = LinkGuard();
  bool _smallFrames = false;
  int _epoch = 0;
  BridgeLanes _lanes = BridgeLanes();
  bool _priorityText = false;
  bool _priorityMedia = false;
  bool _otaActive = false;
  bool _restarting = false;
  bool get priorityText => _priorityText;
  bool get priorityMedia => _priorityMedia;
  bool get smallFrames => _smallFrames;

  final _repairClock = Stopwatch();
  bool _repairing = false;

  // A dashboard restart can leave Android connected to removed GATT handles.
  // Never interpret app/plugin errors as ATT errors or clear the user's bond.
  bool _repairStale(Object error, int epoch) {
    if (error is! FlutterBluePlusException ||
        error.platform != ErrorPlatform.android ||
        (error.code != 1 && error.code != 0x12) ||
        epoch != _epoch || _userInitiatedDisconnect || _guard.paused ||
        _savedRemoteId == null || _device?.remoteId.str != _savedRemoteId ||
        _firstHandshake != null || _repairing ||
        (_repairClock.isRunning && _repairClock.elapsed.inSeconds < 120)) {
      return false;
    }
    _repairing = true;
    _repairClock..reset()..start();
    AppLog.i('ble', 'Invalid ATT handle: refreshing services once');
    unawaited(restart().catchError((Object e) {
      AppLog.i('ble', 'GATT refresh failed: ${e.runtimeType}');
    }).whenComplete(() { _repairing = false; }));
    return true;
  }

  void _pauseRetry() {
    _userInitiatedDisconnect = true;
    _linkWatchdog?.cancel();
    _reconnectTimer?.cancel();
    _reconnectTimer = null;
    _linkWatchdog = null;
    AppLog.i('ble', 'Repeated short links: paused until Restart BLE');
    final dev = _device;
    if (dev != null) unawaited(dev.disconnect().catchError((_) {}));
  }
  final _decoder = ChunkedDecoder();
  final _fg = ForegroundBridge();

  BleConnState _state = BleConnState.idle;
  BluetoothDevice? _device;
  BluetoothCharacteristic? _inbound;
  BluetoothCharacteristic? _outbound;
  // Optional — null when the head unit's firmware predates the time
  // characteristic. We only push the clock when this is non-null.
  BluetoothCharacteristic? _time;
  // Optional — null when the firmware predates the OTA-from-app feature.
  // Read on demand from the firmware-update screen.
  BluetoothCharacteristic? _otaInfo;
  // Optional — null when the firmware predates BLE OTA (...0007/...0008).
  // Present together; drive the over-BLE firmware flash (see bleOta).
  BluetoothCharacteristic? _recovery;
  BluetoothCharacteristic? _otaCtrl;
  BluetoothCharacteristic? _otaData;
  // Optional — null when the firmware predates the file manager (...0009/...000a).
  // Present together; drive the device file browser (see FileManager).
  BluetoothCharacteristic? _fileCtrl;
  BluetoothCharacteristic? _fileData;
  // Optional — null when the firmware predates the battery characteristic
  // (...000d). Read every 30 s so the app can show the pack charge at home.
  BluetoothCharacteristic? _batteryChar;
  // Optional — null when the firmware predates the firmware-prompt
  // characteristic (...000e). Offers a newer bundled image and carries the
  // rider's answer back (see fw_prompt.dart).
  BluetoothCharacteristic? _fwPrompt;
  final _fwPromptCtrl = StreamController<FwPromptChoice>.broadcast();
  StreamSubscription<List<int>>? _fwPromptSub;
  final _batteryCtrl = StreamController<BikeBattery>.broadcast();
  BikeBattery? _battery;
  Timer? _batteryTimer;
  bool _batteryReading = false;
  int? _batterySavedPercent;
  DateTime? _batterySavedAt;
  // Optional — the head unit's separate Nordic UART Service (VESC-Tool bridge).
  // Present together; drive the LISP editor (see lib/ble/vesc/). Absent on
  // firmware without the bridge.
  BluetoothCharacteristic? _nusRx;
  BluetoothCharacteristic? _nusTx;
  Timer? _clockTimer;
  StreamSubscription<List<int>>? _outSub;
  StreamSubscription<BluetoothConnectionState>? _connSub;

  // Tracks the device we're actively auto-reconnecting to. Cleared by
  // an explicit user-initiated disconnect (e.g. forget device) so we
  // don't fight the user's intent.
  String? _savedRemoteId;
  bool _userInitiatedDisconnect = false;

  // Reconnect state machine. The OS-level autoConnect link can come up
  // (ACL connected) without the GATT handshake succeeding — and once it's
  // up, the stack will NOT re-emit `connected`, so a failed handshake
  // would wedge us in `disconnected` forever while the radio link stays
  // alive (the "reconnects but no data" symptom). We retry the handshake
  // and, if it still won't complete, force a clean disconnect+reconnect.
  bool _handshaking = false;
  int _reconnectAttempt = 0;
  Timer? _reconnectTimer;

  /// Keeps asking while a paired head unit is away.
  ///
  /// The OS-level autoConnect request is supposed to survive a remote
  /// disconnect, and mostly does — but not after we cancel it ourselves, and
  /// not, on this Samsung, after the head unit reboots: the head unit came
  /// back advertising and nothing connected to it for minutes (its log showed
  /// no GAP connect at all) until the app was force-stopped. A head unit
  /// reboots on every firmware flash and every power cycle of the bike, so
  /// "the OS will handle it" is not good enough.
  Timer? _linkWatchdog;
  final _idleBackoff = ReconnectBackoff();

  Stream<BleConnState> get state => _stateCtrl.stream;
  Stream<InboundCommand> get commands => _cmdCtrl.stream;
  BleConnState get currentState => _state;
  BluetoothDevice? get device => _device;
  String? get savedRemoteId => _savedRemoteId;

  /// Latest pack reading; set from the link when present, otherwise restored
  /// from the cache written by the previous run.
  BikeBattery? get battery => _battery;
  Stream<BikeBattery> get batteryUpdates => _batteryCtrl.stream;

  /// Pull the persisted remote id and, if present, kick off a background
  /// auto-connect attempt. Safe to call once at app boot.
  Future<void> resumeIfPaired() async {
    final p = await SharedPreferences.getInstance();
    // The bike is normally off by the time its charge is checked; the cached
    // reading is what makes "last known" possible at all.
    final cached = BikeBattery.loadFrom(p);
    if (cached != null && _battery == null) {
      _battery = cached;
      if (!_batteryCtrl.isClosed) _batteryCtrl.add(cached);
    }
    _savedRemoteId = p.getString(_prefSavedId);
    if (_savedRemoteId == null) return;
    // Use `unawaited` semantics — boot path mustn't block on a BLE scan.
    // flutter_blue_plus's autoConnect:true returns immediately and lets
    // the OS hold the connection request.
    unawaited(_attachKnownDevice(_savedRemoteId!));
  }

  /// Guards against two attaches overlapping.
  ///
  /// Each one cancels the queued request and asks again; two of them racing
  /// (the boot-time resume and the watchdog, say) left TWO links up to the
  /// same head unit, 130 ms apart. Both subscribed, both wrote, and the head
  /// unit's bridge binding flipped between them — the panel got nothing while
  /// the app was sure it was connected.
  bool _attaching = false;

  Future<void> _attachKnownDevice(String remoteId) async {
    if (_attaching || _guard.paused || remoteId != _savedRemoteId) return;
    _attaching = true;
    try {
      await _attachOnce(remoteId);
    } finally {
      _attaching = false;
    }
  }

  Future<void> _attachOnce(String remoteId) async {
    final dev = BluetoothDevice.fromId(remoteId);
    _device = dev;
    _userInitiatedDisconnect = false;
    _connSub?.cancel();
    _connSub = dev.connectionState.listen(_onConnectionStateChanged);
    _setState(BleConnState.connecting);
    // Cancel whatever is already queued for this device before asking again.
    // With autoConnect the request lives in the OS, and asking twice without
    // cancelling opens a second link: a Samsung held two connections to the
    // head unit at once, both writing, and the head unit's bridge binding
    // flipped between them several times a second — half the map tiles were
    // acknowledged on the wrong link and never arrived.
    //
    // Awaited, not fired off: a cancellation that lands after the new request
    // cancels that one instead, and nothing reconnects at all.
    try {
      await dev.disconnect();
    } on Object {
      // Nothing was queued. That is the normal first attach.
    }
    if (_userInitiatedDisconnect) return;
    // autoConnect:true → Android queues the GATT connect; the OS wakes
    // when the peripheral advertises. iOS handles the equivalent through
    // CoreBluetooth's stored-peripheral mechanism, but only if the user
    // accepted the system pairing prompt on first connect.
    // mtu MUST be null with autoConnect — the package's default is 512
    // and the assertion `(mtu == null) || !autoConnect` would trip.
    dev.connect(autoConnect: true, mtu: null).catchError((_) {});
    _armLinkWatchdog();
  }

  /// The head unit's adv packet carries the NUS UUID (legacy, for VESC
  /// Tool) plus the device name in the scan response. The NotifBridge
  /// service isn't advertised because two 128-bit UUIDs don't fit in
  /// 31 bytes — so we scan unfiltered and let the user pick by name.
  ///
  /// [mutateState] drives the scanning/idle state pushes. The pairing screen
  /// wants them; the LISP editor's adapter picker does not — it scans while a
  /// head unit may be connected, and clobbering the state would make the UI
  /// paint "not connected" and hide the head-unit tiles.
  Future<List<ScanResult>> scan(
      {Duration timeout = const Duration(seconds: 6),
      bool mutateState = true}) async {
    if (mutateState) _setState(BleConnState.scanning);
    final results = <String, ScanResult>{};
    final sub = FlutterBluePlus.scanResults.listen((batch) {
      for (final r in batch) {
        final name = r.advertisementData.advName.isNotEmpty
            ? r.advertisementData.advName
            : r.device.platformName;
        if (name.isEmpty) continue;
        results[r.device.remoteId.str] = r;
      }
    });
    await FlutterBluePlus.startScan(timeout: timeout);
    await FlutterBluePlus.isScanning.where((s) => !s).first;
    await sub.cancel();
    if (mutateState) _setState(BleConnState.idle);
    return results.values.toList();
  }

  Completer<void>? _firstHandshake;

  /// One-shot pairing flow triggered from the UI. Persists the remote id
  /// only after the first clean handshake so we don't trap ourselves
  /// auto-reconnecting to a device that isn't actually a NotifBridge
  /// head unit.
  Future<void> connect(BluetoothDevice device) async {
    await _teardown();
    _guard.reset();
    _device = device;
    _userInitiatedDisconnect = false;
    _setState(BleConnState.connecting);

    _firstHandshake = Completer<void>();
    _connSub = device.connectionState.listen(_onConnectionStateChanged);

    // flutter_blue_plus's `connect()` defaults mtu to 512, which conflicts
    // with autoConnect:true (the OS-level autoConnect path doesn't accept
    // a pre-negotiation MTU). Pass mtu:null explicitly and run requestMtu
    // ourselves once the link is up — see _completeHandshake().
    // With autoConnect:true this returns immediately; the link comes up
    // asynchronously through the connectionState stream.
    await device.connect(autoConnect: true, mtu: null);
    _armLinkWatchdog();

    // Wait for connectionState→connected→_completeHandshake to succeed.
    // First-attempt timeout: 20 s covers a slow GATT discovery on real
    // hardware. If the device never advertises within that window, surface
    // the failure to the UI so the user can retry.
    try {
      await _firstHandshake!.future.timeout(const Duration(seconds: 20));
    } on TimeoutException {
      _firstHandshake = null;
      await _teardown();
      throw StateError('timeout: device did not connect within 20 s');
    }
    _firstHandshake = null;

    final p = await SharedPreferences.getInstance();
    await p.setString(_prefSavedId, device.remoteId.str);
    _savedRemoteId = device.remoteId.str;

    await _fg.start();
  }

  /// Connect by remote id. Used by the background task isolate, which receives
  /// only the serializable id over the port (not the BluetoothDevice object).
  Future<void> connectById(String remoteId) =>
      connect(BluetoothDevice.fromId(remoteId));

  /// Send a pre-encoded PDU body for the given kind. The background task gets
  /// the already-`encode()`d message bytes over the port and forwards them
  /// here, so this just maps the kind back to its [PduType].
  Future<void> sendRaw(String kind, Uint8List body) {
    switch (kind) {
      case 'notif':
        return _send(PduType.notification, body);
      case 'media':
        return _send(PduType.media, body);
      case 'icon':
        return _send(PduType.icon, body);
      case 'albumArt':
        return _send(PduType.albumArt, body);
    }
    return Future.value();
  }

  Future<void> _completeHandshake(BluetoothDevice device, int epoch) async {
    void checkLink() {
      if (_epoch != epoch || _userInitiatedDisconnect || _device != device) {
        throw StateError('stale BLE handshake');
      }
    }
    try {
      // 512 matches the head unit's preferred MTU: a whole LISP read chunk
      // (~415 B framed) then arrives in one notification instead of two.
      // Android caps at 517 and negotiates down for peers that ask for less,
      // so this is safe against older firmware still preferring 256.
      await device.requestMtu(512);
    } catch (_) {}
    final services = await device.discoverServices();
    checkLink();
    final svc = services.firstWhere(
      (s) => s.uuid.toString().toLowerCase() == NotifBridgeUuids.service,
      orElse: () => throw StateError('NotifBridge service not found'),
    );
    _inbound = svc.characteristics.firstWhere(
      (c) => c.uuid.toString().toLowerCase() == NotifBridgeUuids.charInbound,
    );
    _outbound = svc.characteristics.firstWhere(
      (c) => c.uuid.toString().toLowerCase() == NotifBridgeUuids.charOutbound,
    );
    // Optional characteristics — absent on older firmware. Probe by UUID
    // and leave the field null if the head unit doesn't advertise it.
    _time = null;
    _otaInfo = null;
    _otaCtrl = null;
    _recovery = null;
    _otaData = null;
    _fileCtrl = null;
    _fileData = null;
    _batteryChar = null;
    _fwPrompt = null;
    for (final c in svc.characteristics) {
      final u = c.uuid.toString().toLowerCase();
      if (u == NotifBridgeUuids.charTime) _time = c;
      if (u == NotifBridgeUuids.charOtaInfo) _otaInfo = c;
      if (u == '7b4e4f00-3f8e-4d2a-9d5c-2c9f1a6e0020') _recovery = c;
      if (u == NotifBridgeUuids.charOtaCtrl) _otaCtrl = c;
      if (u == NotifBridgeUuids.charOtaData) _otaData = c;
      if (u == NotifBridgeUuids.charFileCtrl) _fileCtrl = c;
      if (u == NotifBridgeUuids.charFileData) _fileData = c;
      if (u == NotifBridgeUuids.charBattery) _batteryChar = c;
      if (u == NotifBridgeUuids.charFwPrompt) _fwPrompt = c;
    }
    // Recovery keeps the OTA link but has no renderer/filesystem workers.
    final recovery = _recovery;
    if (recovery != null) {
      try {
        final status = RecoveryStatus.parse(await recovery.read());
        if (status.recovery) {
          _fileCtrl = null;
          _fileData = null;
        }
      } catch (_) {
        // Optional metadata must not prevent connecting for a firmware update.
      }
    }
    // Separate NUS service (VESC-Tool bridge) for the LISP editor — optional.
    _nusRx = null;
    _nusTx = null;
    for (final s in services) {
      if (s.uuid.toString().toLowerCase() != NusUuids.service) continue;
      for (final c in s.characteristics) {
        final u = c.uuid.toString().toLowerCase();
        if (u == NusUuids.rx) _nusRx = c;
        if (u == NusUuids.tx) _nusTx = c;
      }
    }
    _smallFrames = false;
    _priorityText = false;
    _priorityMedia = false;
    if (_otaInfo != null) {
      final info = OtaInfo.parse(await _otaInfo!.read());
      final model = info?.model;
      checkLink();
      _smallFrames = model == 'tf811';
      final build = info?.tfBuild ?? 0;
      _priorityText = _smallFrames && build >= 12;
      _priorityMedia = _smallFrames && build >= 18;
      AppLog.i('ble','priority text: $_priorityText, media: $_priorityMedia, board: $model, build: $build');
      _guard.linux = _smallFrames || model == 'rpi3a';
    }
    await _outbound!.setNotifyValue(true);
    checkLink();
    await _outSub?.cancel();
    _outSub = _outbound!.onValueReceived.listen(_onOutbound);
    await _startFwPrompt();
    checkLink();
    _setState(BleConnState.connected);
    _startClock();
    _startBatteryPolling();
  }

  /// Push local wall-clock time to the head unit every 15 s (and once
  /// immediately) so its dashboard can show "HH:MM" without an on-device
  /// RTC. No-op when the firmware lacks the time characteristic. The head
  /// unit hides the label on its own if writes stop for 30 s.
  void _startClock() {
    _clockTimer?.cancel();
    if (_time == null) return;
    _pushTime();
    _clockTimer = Timer.periodic(const Duration(seconds: 15), (_) => _pushTime());
  }

  Future<void> _pushTime() async {
    final ch = _time;
    if (ch == null || _state != BleConnState.connected || _otaActive) return;
    final now = DateTime.now();
    try {
      await ch.write([now.hour, now.minute], withoutResponse: true);
    } catch (_) {
      // Transient link hiccup — the next 15 s tick retries; the head unit
      // keeps the last value visible until its 30 s TTL lapses.
    }
  }

  /// Read the pack state once on connect, then every 30 s. The charge changes
  /// slowly, but a rider who just opened the app should not have to wait for
  /// the next tick — hence the immediate first read.
  void _startBatteryPolling() {
    _batteryTimer?.cancel();
    _batteryTimer = null;
    if (_batteryChar == null) return;
    unawaited(_readBattery());
    _batteryTimer = Timer.periodic(
        const Duration(seconds: 30), (_) => unawaited(_readBattery()));
  }

  void _stopBatteryPolling() {
    _batteryTimer?.cancel();
    _batteryTimer = null;
  }

  Future<void> _readBattery() async {
    final ch = _batteryChar;
    if (ch == null || _state != BleConnState.connected || _batteryReading || _otaActive) {
      return;
    }
    _batteryReading = true;
    final epoch = _epoch;
    try {
      final reading = BikeBattery.parse(await ch.read());
      if (reading == null || reading.percent == null) {
        // The link is up but the selected pack source is not answering (BMS
        // offline, controller silent). Keep the last charge on screen, but do
        // not keep calling it live.
        _markBatteryStale();
        return;
      }
      final previous = _battery;
      final current = BikeBattery(
        percent: reading.percent,
        voltageV: reading.voltageV ?? previous?.voltageV,
        remainingAh: reading.remainingAh ?? previous?.remainingAh,
        at: reading.at,
        live: true,
      );
      _battery = current;
      if (!_batteryCtrl.isClosed) _batteryCtrl.add(current);
      // The charge changes slowly and the same reading repeats every 30 s.
      // Persist a change at once, otherwise only every five minutes — a flash
      // write per poll would be pure wear.
      final now = DateTime.now();
      if (current.percent != _batterySavedPercent ||
          _batterySavedAt == null ||
          now.difference(_batterySavedAt!) >= const Duration(minutes: 5)) {
        _batterySavedPercent = current.percent;
        _batterySavedAt = now;
        final p = await SharedPreferences.getInstance();
        await current.saveTo(p);
      }
    } catch (e) {
      _repairStale(e, epoch);
      // The next tick retries. The previous reading stays on screen, marked
      // by its age; a transient GATT error is not worth clearing it.
    } finally {
      _batteryReading = false;
    }
  }

  /// The link dropped: keep the number, but stop calling it live.
  void _markBatteryStale() {
    final b = _battery;
    if (b == null || !b.live) return;
    _battery = b.copyWith(live: false);
    if (!_batteryCtrl.isClosed) _batteryCtrl.add(_battery!);
  }

  /// Whether the connected head unit exposes the OTA-from-app feature.
  bool get supportsOta => _otaInfo != null;

  /// Whether the connected head unit can show the "new firmware" dialog
  /// (...000e). Older firmware does not, so the app stays quiet there.
  bool get supportsFwPrompt => _fwPrompt != null;

  /// The rider's answers on the head unit's firmware dialog.
  Stream<FwPromptChoice> get fwPromptChoices => _fwPromptCtrl.stream;

  Future<void> _startFwPrompt() async {
    await _stopFwPrompt();
    final ch = _fwPrompt;
    if (ch == null) return;
    try {
      await ch.setNotifyValue(true);
      _fwPromptSub = ch.onValueReceived.listen((raw) {
        final choice = parseFwPromptChoice(raw);
        if (choice != null && !_fwPromptCtrl.isClosed) {
          _fwPromptCtrl.add(choice);
        }
      });
    } catch (_) {
      // No notifications means no answer; leave the feature off rather than
      // offer an update nobody can accept.
      _fwPrompt = null;
      await _stopFwPrompt();
    }
  }

  Future<void> _stopFwPrompt() async {
    await _fwPromptSub?.cancel();
    _fwPromptSub = null;
  }

  /// Offer [offer] to the head unit. Returns false when the link or the
  /// characteristic is gone.
  Future<bool> sendFwPrompt(String text) async {
    final ch = _fwPrompt;
    if (ch == null || _state != BleConnState.connected) return false;
    try {
      await ch.write(utf8.encode(text));
      return true;
    } catch (_) {
      return false;
    }
  }

  Future<void> sendFwPromptProgress(int percent) async {
    final ch = _fwPrompt;
    if (ch == null || _state != BleConnState.connected) return;
    try {
      await ch.write(utf8.encode(FwPromptOffer.progress(percent)));
    } catch (_) {}
  }

  Future<void> sendFwPromptFailed(String text) async {
    final ch = _fwPrompt;
    if (ch == null || _state != BleConnState.connected) return;
    try {
      await ch.write(utf8.encode(FwPromptOffer.failed(text)));
    } catch (_) {}
  }

  /// Read the head unit's SoftAP credentials + OTA endpoint + firmware
  /// version. Returns null if the firmware lacks the characteristic or the
  /// read fails / payload is malformed.
  Future<OtaInfo?> readOtaInfo() async {
    final ch = _otaInfo;
    if (ch == null || _state != BleConnState.connected) return null;
    try {
      final raw = await ch.read();
      return OtaInfo.parse(raw);
    } catch (_) {
      return null;
    }
  }

  /// Optional recovery status; absent on firmware before 1.3.50.
  Future<Map<String, dynamic>?> readRecovery() async {
    final ch = _recovery;
    if (ch == null || _state != BleConnState.connected) {
      return null;
    }
    final bytes = await ch.read();
    RecoveryStatus.parse(bytes); // Reject unsupported/malformed status.
    return jsonDecode(utf8.decode(bytes)) as Map<String, dynamic>;
  }

  Future<void> recoveryCommand(int op, int nonce) async {
    final ch = _recovery;
    final raw = await readRecovery();
    if (ch == null || raw == null) throw StateError('Recovery unavailable');
    final status = RecoveryStatus(raw);
    if (status.nonce != nonce) {
      throw StateError('Device restarted; refresh status');
    }
    await ch.write(status.command(op), withoutResponse: false);
  }

  /// Whether the connected head unit can be flashed straight over BLE
  /// (firmware exposes the ...0007/...0008 OTA characteristics).
  bool get supportsBleOta => _otaCtrl != null && _otaData != null;

  /// Flash [image] to the head unit over the BLE link (no WiFi/SoftAP hop).
  /// [digest] is the 32-byte SHA-256 of [image]; the head unit verifies it
  /// before committing. [onUpload] reports the upload fraction (0..1) and
  /// [onVerify] fires once the bytes are sent and the device is
  /// writing/verifying. Returns whether the flash succeeded plus, on failure,
  /// an i18n key (see lib/i18n/strings.dart) the UI maps to localized text —
  /// this layer has no BuildContext. Never throws.
  Future<({bool ok, String? errorKey})> bleOta(
    Uint8List image,
    Uint8List digest, {
    bool tf811 = false,
    void Function(double fraction)? onUpload,
    void Function()? onVerify,
  }) async {
    final ctrl = _otaCtrl;
    final data = _otaData;
    if (ctrl == null || data == null || _state != BleConnState.connected) {
      return (ok: false, errorKey: 'fw.ota.err.noconn');
    }
    if (digest.length != 32) {
      return (ok: false, errorKey: 'fw.ota.err.badsha');
    }

    // Broadcast so we can arm a fresh one-shot listener for each handshake
    // step without re-listening to a single-subscription stream.
    final events = StreamController<({int status, int detail})>.broadcast();
    StreamSubscription<List<int>>? sub;
    int? midUploadError;
    _otaActive = true;
    try {
      await setLinkSpeed(fast: true);
      await ctrl.setNotifyValue(true);
      sub = ctrl.onValueReceived.listen((raw) {
        if (raw.isEmpty) return;
        final bd = ByteData.sublistView(Uint8List.fromList(raw));
        final status = bd.getUint8(0);
        final detail = raw.length >= 5 ? bd.getUint32(1, Endian.little) : 0;
        if (status == BleOta.stError) midUploadError = detail;
        events.add((status: status, detail: detail));
      });

      // BEGIN: [op][u32 len LE][32B sha256]. Arm the READY/ERROR future
      // *before* writing so a fast reply can't slip past on the broadcast
      // stream.
      final readyF = events.stream
          .firstWhere((e) =>
              e.status == BleOta.stReady || e.status == BleOta.stError)
          .timeout(const Duration(seconds: 10));
      unawaited(readyF.catchError((_) => (status: BleOta.stError, detail: 0)));
      final begin = Uint8List(1 + 4 + 32);
      begin[0] = BleOta.opBegin;
      ByteData.sublistView(begin, 1, 5).setUint32(0, image.length, Endian.little);
      begin.setRange(5, 37, digest);
      await _writeOtaCtrl(ctrl, begin);

      final ready = await readyF;
      if (ready.status != BleOta.stReady) {
        return (ok: false, errorKey: BleOta.errKey(ready.detail));
      }

      final maxChunk = ready.detail > 0 ? ready.detail : 244;
      final mtu = _device?.mtuNow ?? 247;
      final chunkSize = tf811 ? 15 : (mtu - 3).clamp(20, maxChunk);
      final total = image.length;
      var off = 0;
      onUpload?.call(0);
      while (off < total) {
        if (_state != BleConnState.connected) {
          return (ok: false, errorKey: 'fw.ota.err.linklost');
        }
        if (midUploadError != null) {
          return (ok: false, errorKey: BleOta.errKey(midUploadError!));
        }
        final end = (off + chunkSize) < total ? off + chunkSize : total;
        if (tf811) {
          // Single legacy ATT packet: opcode, absolute offset, 15 bytes.
          final received = end == total
              ? events.stream.firstWhere((e) =>
                  e.status == BleOta.stError ||
                  (e.status == BleOta.stProgress && e.detail == total))
              : null;
          if (received != null) {
            unawaited(received.catchError((_) => (status: BleOta.stError, detail: 0)));
          }
          final pkt = Uint8List(5 + end - off);
          pkt[0] = 4;
          ByteData.sublistView(pkt).setUint32(1, off, Endian.little);
          pkt.setRange(5, pkt.length, image, off);
          await _writeOtaCtrl(ctrl, pkt);
          if (received != null) {
            final ack = await received.timeout(const Duration(seconds: 25));
            if (ack.status == BleOta.stError) {
              return (ok: false, errorKey: BleOta.errKey(ack.detail));
            }
          }
        } else {
          await _writeOtaData(data, Uint8List.sublistView(image, off, end));
        }
        off = end;
        onUpload?.call(off / total);
      }

      // END: arm the DONE/ERROR future before writing. The device's
      // flash+verify pass takes several seconds.
      onVerify?.call();
      final doneF = events.stream
          .firstWhere((e) =>
              e.status == BleOta.stDone || e.status == BleOta.stError)
          .timeout(const Duration(seconds: 120));
      unawaited(doneF.catchError((_) => (status: BleOta.stError, detail: 0)));
      await _writeOtaCtrl(ctrl, Uint8List.fromList([BleOta.opEnd]));

      final done = await doneF;
      if (done.status == BleOta.stDone) return (ok: true, errorKey: null);
      return (ok: false, errorKey: BleOta.errKey(done.detail));
    } on TimeoutException {
      // Best-effort cancel so a stale staging buffer doesn't linger.
      try {
        await ctrl.write(Uint8List.fromList([BleOta.opAbort]),
            withoutResponse: false);
      } catch (_) {}
      return (ok: false, errorKey: 'fw.ota.err.timeout');
    } catch (_) {
      return (ok: false, errorKey: 'fw.ota.blefail');
    } finally {
      _otaActive = false;
      await sub?.cancel();
      await events.close();
      // On success the head unit reboots and the link drops anyway; on
      // failure hand the radio back to normal duty.
      await setLinkSpeed(fast: false);
    }
  }

  Future<void> _writeOtaCtrl(BluetoothCharacteristic ctrl, Uint8List pkt) async {
    var attempt = 0;
    while (true) {
      try {
        await _lanes.write(() => ctrl.write(pkt, withoutResponse: false));
        return;
      } on PlatformException catch (e) {
        final msg = (e.message ?? '').toLowerCase();
        final busy = msg.contains('busy') || msg.contains('201');
        if (!busy || attempt >= 6) rethrow;
        attempt++;
        await Future.delayed(Duration(milliseconds: 15 * attempt));
      }
    }
  }

  /// Write one OTA data chunk. Android reports BUSY (status 201) on a
  /// write-without-response when the controller's TX credits are exhausted;
  /// they come back at the next connection event, so wait roughly one
  /// interval and try again *without* response. Only after a run of misses
  /// fall back to an acknowledged write — that path costs a full ATT round
  /// trip per chunk (one chunk per connection event), and [_send]'s
  /// "fall back after two 15 ms retries" made most of a firmware image go
  /// that slow way whenever the stack was under pressure.
  Future<void> _writeOtaData(BluetoothCharacteristic ch, Uint8List chunk) async {
    const fastAttempts = 6;
    var attempt = 0;
    while (true) {
      try {
        await ch.write(chunk, withoutResponse: attempt < fastAttempts);
        return;
      } on PlatformException catch (e) {
        final msg = (e.message ?? '').toLowerCase();
        final busy = msg.contains('busy') || msg.contains('201');
        if (!busy || attempt >= 12) rethrow;
        attempt++;
        await Future.delayed(Duration(milliseconds: 10 * attempt));
      }
    }
  }

  void _onConnectionStateChanged(BluetoothConnectionState s) {
    if (s == BluetoothConnectionState.connected && _device != null) {
      // The OS-level ACL link just came up (first connect or an autoConnect
      // reconnect). Run the GATT handshake on top of it.
      if (_userInitiatedDisconnect || _guard.paused || _handshaking || isConnected) return;
      _guard.up();
      _handleLinkUp(_device!);
    } else if (s == BluetoothConnectionState.disconnected) {
      _epoch++;
      _handshaking = false;
      _lanes = BridgeLanes();
      if (!_userInitiatedDisconnect && _guard.down()) _pauseRetry();
      _clockTimer?.cancel();
      _clockTimer = null;
      _stopBatteryPolling();
      _markBatteryStale();
      _setState(BleConnState.disconnected);
      _armLinkWatchdog();
      // Deliberately NOT re-arming here. With autoConnect:true this event
      // fires as a matter of course — once when the request is queued, and
      // again on transients while the link is perfectly alive — and cycling
      // the link on each one tore down a working connection every few
      // seconds (tiles crawled to one every twenty seconds, and
      // flutter_blue_plus started logging its 2 s disconnect gap). The
      // watchdog below is the one that re-arms, and only after the link has
      // been genuinely absent for a while.
      // The foreground service stays up regardless (it hosts this whole BLE
      // isolate — see ble_host.dart), so the link can come back without the
      // app being relaunched.
    }
  }

  /// Discover services, request the larger MTU and subscribe to NOTIFY on
  /// top of a freshly-up ACL link. Retries a few times, then — if the
  /// handshake still won't complete — forces a clean disconnect+reconnect.
  ///
  /// This is the fix for "BLE reconnects but no data flows": with
  /// autoConnect:true the stack reconnects the ACL link but never re-emits
  /// `connected`, so a single failed handshake (a transient GATT error, or
  /// a stale service cache after the head unit rebooted) used to leave us
  /// stuck in `disconnected` while the radio link was up — every _send()
  /// then silently no-ops. Now we never give up while a paired device is
  /// reachable; we keep cycling the link until the handshake takes.
  Future<void> _handleLinkUp(BluetoothDevice device) async {
    // Ignore duplicate `connected` events / overlapping attempts.
    if (_handshaking) return;
    _handshaking = true;
    final epoch = _epoch;
    try {
      Object? lastErr;
      for (var attempt = 0; attempt < 3; attempt++) {
        if (_userInitiatedDisconnect || epoch != _epoch) return;
        try {
          await _completeHandshake(device, epoch);
          _reconnectAttempt = 0; // success — reset the backoff
          _fg.start();
          _firstHandshake?.complete();
          return;
        } catch (e) {
          if (_repairStale(e, epoch)) return;
          lastErr = e;
          await Future.delayed(Duration(milliseconds: 300 * (attempt + 1)));
        }
      }
      if (_userInitiatedDisconnect || epoch != _epoch) return;
      // Handshake won't complete on this link.
      _setState(BleConnState.disconnected);
      final fh = _firstHandshake;
      if (fh != null && !fh.isCompleted) {
        // First interactive connect() owns its own 20 s timeout + teardown;
        // surface the error there instead of force-looping underneath it.
        fh.completeError(lastErr ?? StateError('handshake failed'));
        return;
      }
      // Background auto-reconnect: drop the link and reconnect cleanly so
      // Android re-runs service discovery (autoConnect alone won't).
      if (_guard.linux && _reconnectAttempt >= 2) {
        _pauseRetry();
      } else {
        _scheduleForceReconnect();
      }
    } finally {
      if (_epoch == epoch) _handshaking = false;
    }
  }

  /// Tear the current link down and re-arm autoConnect after a backoff, so
  /// the next `connected` event runs a fresh GATT discovery. On Android we
  /// also flush the GATT cache first — after the head unit reboots, the
  /// stack can otherwise hand back stale attribute handles and every write
  /// lands nowhere (link up, no data). Capped backoff covers a head unit
  /// that's still booting.
  /// Recover a stalled autoConnect request, progressively less often while
  /// the head unit is away. The OS can still connect immediately between
  /// these manual retries. No periodic watchdog runs on a working link.
  void _armLinkWatchdog() {
    if (_linkWatchdog?.isActive ?? false) return;
    if (_state == BleConnState.connected || _userInitiatedDisconnect) return;
    _linkWatchdog = Timer(_idleBackoff.delay, () {
      _linkWatchdog = null;
      if (_userInitiatedDisconnect || _savedRemoteId == null) return;
      if (_state == BleConnState.connected) {
        _idleBackoff.reset();
        return;
      }
      if (_handshaking || (_reconnectTimer?.isActive ?? false)) {
        _armLinkWatchdog();
        return;
      }
      _idleBackoff.didRetry();
      _scheduleForceReconnect();
    });
  }

  void _scheduleForceReconnect() {
    if (_userInitiatedDisconnect || _savedRemoteId == null) return;
    _reconnectAttempt++;
    final delayMs = (500 * _reconnectAttempt).clamp(500, 8000);
    _reconnectTimer?.cancel();
    _reconnectTimer = Timer(Duration(milliseconds: delayMs), () async {
      if (_userInitiatedDisconnect || _savedRemoteId == null) return;
      final dev = _device;
      if (dev != null && Platform.isAndroid) {
        try {
          await dev.clearGattCache();
        } catch (_) {}
      }
      try {
        await dev?.disconnect();
      } catch (_) {}
      if (_userInitiatedDisconnect || _savedRemoteId == null) return;
      unawaited(_attachKnownDevice(_savedRemoteId!));
    });
  }

  /// User-initiated "forget device" — drops the persisted remote id and
  /// tears the link down without re-arming auto-reconnect.
  Future<void> forget() async {
    _userInitiatedDisconnect = true;
    final p = await SharedPreferences.getInstance();
    await p.remove(_prefSavedId);
    _savedRemoteId = null;
    await _teardown();
    // Keep the foreground service alive: it hosts this isolate, and the user
    // may re-pair right away. The notification just flips to "disconnected".
  }

  /// User-initiated "restart BLE" — force a clean reconnect of the saved
  /// device without forgetting it. Unsticks a wedged GATT link (e.g. the app
  /// can't tell which board is connected because a stale service cache handed
  /// back the wrong attributes): drop the link, flush the Android GATT cache
  /// so discovery re-runs, then re-attach. No-op if no device is paired.
  Future<void> restart() async {
    final id = _savedRemoteId;
    if (id == null || _restarting) return;
    _restarting = true;
    try {
      _epoch++;
      _lanes = BridgeLanes();
      _guard.reset();
      _userInitiatedDisconnect = false;
      _handshaking = false;
      _reconnectTimer?.cancel();
      _reconnectTimer = null;
      _reconnectAttempt = 0;
      _idleBackoff.reset();
      _linkWatchdog?.cancel();
      _linkWatchdog = null;
      _clockTimer?.cancel();
      _clockTimer = null;
      _stopBatteryPolling();
      _markBatteryStale();
      await _stopFwPrompt();
      await _outSub?.cancel();
      _outSub = null;
      await _connSub?.cancel();
      _connSub = null;
      _setState(BleConnState.connecting);
      final dev = _device;
      if (dev != null && Platform.isAndroid) {
        try {
          await dev.clearGattCache();
        } catch (_) {}
      }
      try {
        await dev?.disconnect();
      } catch (_) {}
      // Let the OS tear the ACL link fully down before re-arming autoConnect.
      await Future.delayed(const Duration(milliseconds: 500));
      unawaited(_attachKnownDevice(id));
    } finally {
      _restarting = false;
    }
  }

  Future<void> _teardown() async {
    _epoch++;
    _lanes = BridgeLanes();
    _guard.reset();
    _idleBackoff.reset();
    _linkWatchdog?.cancel();
    _linkWatchdog = null;
    _reconnectTimer?.cancel();
    _reconnectTimer = null;
    _reconnectAttempt = 0;
    _handshaking = false;
    _clockTimer?.cancel();
    _clockTimer = null;
    _stopBatteryPolling();
    _markBatteryStale();
    await _connSub?.cancel();
    await _outSub?.cancel();
    await _stopFwPrompt();
    _connSub = null;
    _outSub = null;
    try {
      await _device?.disconnect();
    } catch (_) {}
    _device = null;
    _inbound = null;
    _outbound = null;
    _time = null;
    _otaInfo = null;
    _otaCtrl = null;
    _recovery = null;
    _otaData = null;
    _fileCtrl = null;
    _fileData = null;
    _batteryChar = null;
    _fwPrompt = null;
    _nusRx = null;
    _nusTx = null;
    _setState(BleConnState.idle);
  }

  /// Whether the connected head unit exposes the file manager (...0009/...000a).
  bool get supportsFileManager => _fileCtrl != null && _fileData != null;

  /// Whether the connected head unit exposes the NUS bridge (LISP editor).
  bool get supportsLisp => _nusRx != null && _nusTx != null;

  /// File-manager characteristics + link facts for FileManager. Null/false
  /// when not connected or unsupported.
  BluetoothCharacteristic? get fileCtrlChar => _fileCtrl;
  BluetoothCharacteristic? get fileDataChar => _fileData;

  /// NUS bridge characteristics for the LISP editor (see lib/ble/vesc/).
  BluetoothCharacteristic? get nusRxChar => _nusRx;
  BluetoothCharacteristic? get nusTxChar => _nusTx;
  bool get isConnected => _state == BleConnState.connected;
  int get negotiatedMtu => _device?.mtuNow ?? 247;

  /// Ask Android for a faster (high-priority, 7.5-15 ms interval) or normal
  /// (balanced) connection. Long LISP code transfers are dozens of serialized
  /// round-trips, and the Android default ~45 ms interval dominates their
  /// wall-clock time — high priority speeds them up several times over.
  /// Best-effort: silently a no-op off-Android or when disconnected.
  Future<void> setLinkSpeed({required bool fast}) async {
    final dev = _device;
    if (dev == null || !isConnected) return;
    try {
      await dev.requestConnectionPriority(
          connectionPriorityRequest:
              fast ? ConnectionPriority.high : ConnectionPriority.balanced);
    } catch (_) {
      // android-only API / device just disconnected — speed is a hint anyway
    }
  }

  Future<bool> sendNotification(NotificationMsg n) =>
      _send(PduType.notification, n.encode());

  Future<bool> sendMedia(MediaMsg m) => _send(PduType.media, m.encode());

  Future<bool> sendIcon(IconMsg i) => _send(PduType.icon, i.encode());

  Future<bool> sendAlbumArt(IconMsg i) => _send(PduType.albumArt, i.encode());

  /// Serializes outbound chunks. Drops the whole PDU if the link goes
  /// away mid-transfer; never throws — exceptions bubble up as unhandled
  /// otherwise (Coordinator fires this from a stream listener with no
  /// outer try/catch).
  ///
  /// flutter_blue_plus's `withoutResponse:true` path doesn't internally
  /// queue writes against the GATT stack — back-to-back chunks of a
  /// 50-90 KB album-art PNG slam Android's ATT layer faster than it can
  /// drain and we get `ERROR_GATT_WRITE_REQUEST_BUSY` (status 201).
  /// Retry with a short backoff handles the transient pressure; falling
  /// back to `withoutResponse:false` after a couple of fails forces the
  /// stack to wait for ACKs, slower but unbreakable.
  bool _isUrgent(PduType type) =>
      (_priorityText && type == PduType.notification) ||
      (_priorityMedia && type == PduType.media);

  Future<bool> _send(PduType type, Uint8List body) async {
    if (!isConnected || _otaActive) return false;
    final epoch = _epoch;
    final urgent = _isUrgent(type);
    final timer = Stopwatch()..start();
    var ok = false;
    try {
      await _lanes.add(urgent, () async {
        if (_epoch != epoch || _otaActive) return;
        final queued = timer.elapsedMilliseconds;
        ok = await _sendOne(type, body, epoch);
        if (urgent || queued > 2000) {
          AppLog.i('ble','type=${type.code} bytes=${body.length} queued=${queued}ms total=${timer.elapsedMilliseconds}ms ok=$ok');
        }
      });
    } catch (error) {
      AppLog.i('ble', 'outbound failed: ${error.runtimeType}');
      return false;
    }
    return ok;
  }

  Future<bool> transferArt(IconMsg art, bool Function() current) async {
    if (_otaActive) return false;
    final epoch = _epoch;
    var ok = false;
    await _lanes.add(false, () async {
      if (epoch == _epoch && current() && !_otaActive) {
        final fast = _smallFrames;
        final bytes = fast ? compactCover(art.png) : art.png;
        final payload = IconMsg(hash: art.hash, png: bytes).encode();
        if (fast) await setLinkSpeed(fast: true);
        try {
          final clock = Stopwatch()..start();
          ok = await _sendOne(PduType.albumArt, payload, epoch, current);
          if (fast) {
            AppLog.i('ble', 'cover bytes=${payload.length} elapsed=${clock.elapsedMilliseconds}ms ok=$ok');
          }
          if (!current() || epoch != _epoch) {
            ok = false;
          }
        } finally {
          if (fast && epoch == _epoch && !_otaActive) await setLinkSpeed(fast: false);
        }
      }
    });
    return ok;
  }

  Future<bool> _sendOne(PduType type, Uint8List body, int epoch, [bool Function()? current]) async {
    if (_state != BleConnState.connected || _otaActive) return false;
    final ch = _inbound;
    if (ch == null) return false;
    final urgent = _isUrgent(type);
    final limit = _smallFrames
        ? _guard.framePayload(_device?.mtuNow ?? 23)
        : kMaxChunkPayload;
    final chunks = _encoder.encode(type, body, payloadLimit: limit);
    var index = 0;
    for (final c in chunks) {
      index++;
      var attempt = 0;
      while (true) {
        try {
          // First two tries: fast write-without-response. After that
          // switch to acknowledged writes which the stack can pace.
          if (!urgent && (_priorityText || _priorityMedia) && _lanes.waiting) {
            await _lanes.yieldToText();
          }
          if (current != null && !current()) return false;
          if (epoch != _epoch || !isConnected || ch != _inbound || _otaActive) return false;
          final stride = 4;
          // Each 160 B chunk uses 7x27 B RX fragments (= full RTL8733BS le_pkts=7),
          // so pace every >9 B chunk with ATT Write Response (0x12/0x13) for 0% loss.
          final pace = _smallFrames &&
              (limit > LinkGuard.payload ||
                  index % stride == 0 ||
                  index == chunks.length);
          final wor = !pace && attempt < 2;
          await _lanes.write(() => ch.write(c, withoutResponse: wor));
          break;
        } on PlatformException catch (e) {
          final msg = (e.message ?? '').toLowerCase();
          final busy = msg.contains('busy') || msg.contains('201');
          if (!busy || attempt >= 6) {
            if (!busy &&
                _smallFrames &&
                limit > LinkGuard.payload &&
                epoch == _epoch &&
                isConnected &&
                (msg.contains('timeout') || msg.contains('133'))) {
              _guard.largeWriteFailed();
            }
            // Permanent error or out of retries — drop the rest of the
            // PDU; the head unit will time it out / reasm-drop the
            // partial.
            return false;
          }
          attempt++;
          await Future.delayed(Duration(milliseconds: 20 * attempt));
        } catch (e) {
          final msg = e.toString().toLowerCase();
          if (_smallFrames &&
              limit > LinkGuard.payload &&
              epoch == _epoch &&
              isConnected &&
              (msg.contains('timed out') || msg.contains('133'))) {
            _guard.largeWriteFailed();
          }
          _repairStale(e, epoch);
          return false;
        }
      }
    }
    return true;
  }

  void _onOutbound(List<int> raw) {
    final out = _decoder.feed(Uint8List.fromList(raw));
    if (out == null) return;
    if (out.type == PduType.command) {
      final cmd = InboundCommand.parse(out.body);
      if (cmd != null) _cmdCtrl.add(cmd);
    }
  }

  void _setState(BleConnState s) {
    if (s == BleConnState.connected) {
      _linkWatchdog?.cancel();
      _linkWatchdog = null;
      _idleBackoff.reset();
    }
    if (s != BleConnState.connected) {
      _clockTimer?.cancel();
      _clockTimer = null;
    }
    _state = s;
    _stateCtrl.add(s);
    // Mirror the state into the system shade pill so the user sees
    // "Connected / Disconnected" without opening the app.
    final connected = s == BleConnState.connected;
    final subtitle = switch (s) {
      BleConnState.connected =>
        _device?.platformName.isNotEmpty == true
            ? 'Linked to ${_device!.platformName}'
            : 'Linked to head unit',
      BleConnState.connecting => 'Connecting…',
      BleConnState.scanning => 'Scanning…',
      BleConnState.disconnected => '',
      BleConnState.idle => '',
    };
    _fg.setStatus(connected: connected, subtitle: subtitle).catchError((_) {});
  }
}
