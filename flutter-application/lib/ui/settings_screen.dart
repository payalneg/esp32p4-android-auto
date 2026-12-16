/// Everything that is not the head unit itself, one tap behind this hub:
///   * Display settings — everything about the head unit (link, permissions,
///     pairing, firmware, files). See display_settings_screen.dart.
///   * BLE helper settings — the ESP32-C3 board that bridges BLE buttons and a
///     cadence sensor to the VESC over CAN. See helper_screen.dart.
///   * LISP editor — edit the VESC's script over any NUS link: the head unit's
///     bridge, a stand-alone VESC BLE adapter, or the helper (it exposes the
///     same NUS service), so it works with no head unit at all. See
///     lisp_editor_screen.dart.
///
/// The map/navigation screens live in the separate VESC Display Navigator app;
/// this application only sets up and services the head unit.
library;

import 'dart:async';

import 'package:flutter/material.dart';

import '../ble/ble_proxy.dart';
import '../ble/file_ops.dart';
import '../ble/lisp_models.dart';
import '../diagnostics/problem_report.dart';
import '../firmware/recovery.dart';
import '../helper/helper_proxy.dart';
import '../i18n/strings.dart';
import 'about_screen.dart';
import 'play_ad_banner.dart';
import 'bike_battery_chip.dart';
import 'crash_reports_screen.dart';
import 'display_settings_screen.dart';
import 'helper_screen.dart';
import 'lisp_editor_screen.dart';
import '../log/app_log.dart';
import 'log_screen.dart';

class SettingsScreen extends StatefulWidget {
  const SettingsScreen({super.key});

  @override
  State<SettingsScreen> createState() => _SettingsScreenState();
}

class _SettingsScreenState extends State<SettingsScreen> {
  StreamSubscription<BleConnState>? _connSub;
  int _crashCount = 0;

  /// Number of `.elf` coredumps stored next to the crash reports, or null when
  /// it has not been asked yet (not connected). The head unit writes a coredump
  /// only together with a `.txt` report, so with no reports it is always 0.
  int? _coredumps;

  int? _promptedNonce;
  bool _promptOpen = false;
  bool _sendingCrash = false;

  @override
  void initState() {
    super.initState();
    _connSub = BleProxy.instance.state.listen((st) {
      if (st == BleConnState.connected) {
        unawaited(_checkCrashReports(allowDialog: true));
      } else if (mounted && (_crashCount != 0 || _coredumps != null)) {
        setState(() {
          _crashCount = 0;
          _coredumps = null;
        });
      }
    });
    if (BleProxy.instance.currentState == BleConnState.connected) {
      unawaited(_checkCrashReports(allowDialog: true));
    }
  }

  @override
  void dispose() {
    _connSub?.cancel();
    super.dispose();
  }

  /// Count the coredumps the head unit saved. A crash directory listing is the
  /// only reliable source: whether a board even has the `coredump` partition is
  /// a build-time property the app is not told about.
  Future<int?> _countCoredumps(int reports) async {
    if (reports <= 0) return 0;
    try {
      final listing =
          await FileManagerProxy.instance.listDir(FileOps.crashReportsDir);
      return listing.entries
          .where((e) => !e.isDir && e.name.endsWith('.elf'))
          .length;
    } on Object {
      return null;
    }
  }

  Future<void> _checkCrashReports({required bool allowDialog}) async {
    if (BleProxy.instance.currentState != BleConnState.connected) return;
    try {
      final raw = await BleProxy.instance.readRecovery();
      if (raw == null || !mounted) return;
      final status = RecoveryStatus(raw);
      final cores = await _countCoredumps(status.crashes);
      if (!mounted) return;
      if (status.crashes != _crashCount || cores != _coredumps) {
        setState(() {
          _crashCount = status.crashes;
          _coredumps = cores;
        });
      }
      if (allowDialog &&
          status.crashes > 0 &&
          !_promptOpen &&
          _promptedNonce != status.nonce) {
        _promptedNonce = status.nonce;
        unawaited(_showCrashPrompt(status));
      }
    } on Object catch (_) {}
  }

  Future<void> _showCrashPrompt(RecoveryStatus status) async {
    if (!mounted || _promptOpen) return;
    _promptOpen = true;
    try {
      final action = await showDialog<String>(
        context: context,
        builder: (ctx) => AlertDialog(
          icon: const Icon(Icons.bug_report, color: Colors.orange, size: 32),
          title: Text(t(context, 'crashes.prompt.title')),
          content: Text(tf(context, 'crashes.prompt.body', <String, Object?>{
            'n': status.crashes,
            'reason': status.reasonName,
          })),
          actions: [
            TextButton(
              onPressed: () => Navigator.pop(ctx, 'later'),
              child: Text(t(context, 'crashes.prompt.later')),
            ),
            TextButton(
              onPressed: () => Navigator.pop(ctx, 'open'),
              child: Text(t(context, 'crashes.prompt.open')),
            ),
            FilledButton.icon(
              onPressed: () => Navigator.pop(ctx, 'send'),
              icon: const Icon(Icons.share_outlined, size: 18),
              label: Text(t(context, 'crashes.prompt.send')),
            ),
          ],
        ),
      );
      if (!mounted) return;
      if (action == 'open') {
        await Navigator.push(
          context,
          MaterialPageRoute(builder: (_) => const CrashReportsScreen()),
        );
        unawaited(_checkCrashReports(allowDialog: false));
      } else if (action == 'send') {
        await _sendLatestCrash();
      }
    } finally {
      _promptOpen = false;
    }
  }

  Future<void> _sendLatestCrash() async {
    if (_sendingCrash) return;
    setState(() => _sendingCrash = true);
    try {
      final shared = await ProblemReport.shareLatestCrashReport();
      if (!mounted || shared == null) return;
      final del = await showDialog<bool>(
        context: context,
        builder: (ctx) => AlertDialog(
          title: Text(t(context, 'crashes.delete_after.title')),
          content: Text(t(context, 'crashes.delete_after.body')),
          actions: [
            TextButton(
              onPressed: () => Navigator.pop(ctx, false),
              child: Text(t(context, 'home.forget.cancel')),
            ),
            FilledButton(
              onPressed: () => Navigator.pop(ctx, true),
              child: Text(t(context, 'crashes.delete')),
            ),
          ],
        ),
      );
      if (del == true) {
        await FileManagerProxy.instance
            .deleteEntry('${FileOps.crashReportsDir}/${shared.txtName}');
        if (shared.elfName != null) {
          try {
            await FileManagerProxy.instance
                .deleteEntry('${FileOps.crashReportsDir}/${shared.elfName}');
          } on Object catch (_) {}
        }
        unawaited(_checkCrashReports(allowDialog: false));
      }
    } on Object catch (e) {
      if (mounted) {
        ScaffoldMessenger.of(context).showSnackBar(
          SnackBar(content: Text('${t(context, 'crashes.err')}$e')),
        );
      }
    } finally {
      if (mounted) setState(() => _sendingCrash = false);
    }
  }

  /// "есть" / "нет" / "?" for the Settings card.
  String _coreLabel(BuildContext context, {required bool connected}) {
    if (!connected || _coredumps == null) {
      return t(context, 'crashes.core.unknown');
    }
    return _coredumps! > 0
        ? t(context, 'crashes.core.yes')
        : t(context, 'crashes.core.no');
  }

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      bottomNavigationBar: const bool.fromEnvironment('PLAY_ADS')
          ? const PlayAdBanner()
          : null,
      appBar: AppBar(
        title: Text(t(context, 'settings.title')),
        actions: const [BikeBatteryChip(), SizedBox(width: 8)],
      ),
      body: ListView(
        padding: const EdgeInsets.all(16),
        children: [
          if (_crashCount > 0)
            Card(
              color: Colors.orange.withValues(alpha: 0.16),
              margin: const EdgeInsets.only(bottom: 12),
              child: ListTile(
                leading: _sendingCrash
                    ? const SizedBox(
                        width: 24,
                        height: 24,
                        child: CircularProgressIndicator(strokeWidth: 2),
                      )
                    : const Icon(Icons.bug_report, color: Colors.orange),
                title: Text(t(context, 'crashes.prompt.title')),
                subtitle: Text(tf(context, 'home.crashes.count',
                    <String, Object?>{'n': _crashCount})),
                trailing: TextButton(
                  onPressed: _sendingCrash ? null : _sendLatestCrash,
                  child: Text(t(context, 'crashes.prompt.send')),
                ),
                onTap: () async {
                  await Navigator.push(
                    context,
                    MaterialPageRoute(
                        builder: (_) => const CrashReportsScreen()),
                  );
                  unawaited(_checkCrashReports(allowDialog: false));
                },
              ),
            ),
          StreamBuilder<BleConnState>(
            stream: BleProxy.instance.state,
            initialData: BleProxy.instance.currentState,
            builder: (ctx, snap) {
              final connected = snap.data == BleConnState.connected;
              return _HubCard(
                icon: connected ? Icons.tv : Icons.tv_off,
                iconColor: connected ? Colors.green : null,
                title: t(context, 'home.display.title'),
                subtitle: connected
                    ? t(context, 'home.status.connected')
                    : t(context, 'home.status.disconnected'),
                onTap: () => Navigator.push(
                  context,
                  MaterialPageRoute(
                      builder: (_) => const DisplaySettingsScreen()),
                ),
              );
            },
          ),
          ListenableBuilder(
            listenable: HelperProxy.instance,
            builder: (ctx, _) {
              final connected = HelperProxy.instance.connected;
              return _HubCard(
                icon: connected
                    ? Icons.settings_remote
                    : Icons.settings_remote_outlined,
                iconColor: connected ? Colors.green : null,
                title: t(context, 'home.helper.title'),
                subtitle: connected
                    ? t(context, 'helper.connected')
                    : t(context, 'home.helper.subtitle'),
                onTap: () => Navigator.push(
                  context,
                  MaterialPageRoute(builder: (_) => const HelperScreen()),
                ),
              );
            },
          ),
          StreamBuilder<VescTargetInfo>(
            stream: BleProxy.instance.vescTarget,
            initialData: BleProxy.instance.currentVescTarget,
            builder: (ctx, snap) {
              final target = snap.data;
              return _HubCard(
                icon: Icons.code,
                iconColor: (target?.connected ?? false) ? Colors.green : null,
                title: t(context, 'home.lisp.title'),
                subtitle: _targetLabel(context, target),
                onTap: () => Navigator.push(
                  context,
                  MaterialPageRoute(builder: (_) => const LispEditorScreen()),
                ),
              );
            },
          ),
          StreamBuilder<BleConnState>(
            stream: BleProxy.instance.state,
            initialData: BleProxy.instance.currentState,
            builder: (ctx, snap) {
              final connected = snap.data == BleConnState.connected;
              final cores = _coredumps ?? 0;
              return _HubCard(
                icon: cores > 0 ? Icons.memory : Icons.memory_outlined,
                iconColor: cores > 0 ? Colors.orange : null,
                title: t(context, 'home.crashes.title'),
                subtitle: connected
                    ? tf(context, 'home.crashes.status', <String, Object?>{
                        'n': _crashCount,
                        'core': _coreLabel(context, connected: connected),
                      })
                    : t(context, 'home.crashes.none'),
                onTap: () async {
                  await Navigator.push(
                    context,
                    MaterialPageRoute(
                        builder: (_) => const CrashReportsScreen()),
                  );
                  unawaited(_checkCrashReports(allowDialog: false));
                },
              );
            },
          ),
          const SizedBox(height: 8),
          Card(
            child: ListTile(
              leading: const Icon(Icons.translate),
              title: Text(t(context, 'settings.lang.title')),
              subtitle: Text(t(context,
                  'lang.${LocaleScope.of(context).locale.languageCode}')),
              trailing: const Icon(Icons.chevron_right),
              onTap: () => _showLanguagePicker(context),
            ),
          ),
          ListenableBuilder(
            listenable: AppLog.instance,
            builder: (ctx, _) => Card(
              child: ListTile(
                leading: const Icon(Icons.receipt_long_outlined),
                title: Text(t(context, 'log.title')),
                subtitle: Text(tf(context, 'log.subtitle',
                    <String, Object?>{'n': AppLog.instance.length})),
                trailing: const Icon(Icons.chevron_right),
                onTap: () => Navigator.push(
                  context,
                  MaterialPageRoute(builder: (_) => const LogScreen()),
                ),
              ),
            ),
          ),
          Card(
            child: ListTile(
              leading: const Icon(Icons.info_outline),
              title: Text(t(context, 'home.about.title')),
              trailing: const Icon(Icons.chevron_right),
              onTap: () => Navigator.push(
                context,
                MaterialPageRoute(builder: (_) => const AboutScreen()),
              ),
            ),
          ),
        ],
      ),
    );
  }

  /// Which VESC link the editor would use right now.
  String _targetLabel(BuildContext context, VescTargetInfo? target) {
    if (target == null) return t(context, 'lisp.adapter.none');
    if (target.kind == VescTargetKind.headUnit) {
      return target.headUnitAvailable
          ? t(context, 'lisp.adapter.headunit')
          : t(context, 'lisp.adapter.headunit.off');
    }
    final n = target.name;
    return (n == null || n.isEmpty)
        ? (target.remoteId ?? t(context, 'lisp.adapter.none'))
        : n;
  }

  void _showLanguagePicker(BuildContext context) {
    final notifier = LocaleScope.of(context);
    showModalBottomSheet<void>(
      context: context,
      builder: (ctx) => SafeArea(
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            Padding(
              padding: const EdgeInsets.all(16),
              child: Text(t(context, 'lang.choose'),
                  style: Theme.of(context).textTheme.titleLarge),
            ),
            for (final l in supportedLocales)
              RadioListTile<String>(
                value: l.languageCode,
                groupValue: notifier.locale.languageCode,
                title: Text(t(context, 'lang.${l.languageCode}')),
                onChanged: (v) async {
                  if (v == null) return;
                  await notifier.set(Locale(v));
                  if (ctx.mounted) Navigator.pop(ctx);
                },
              ),
          ],
        ),
      ),
    );
  }
}

/// One big entry point in the settings list.
class _HubCard extends StatelessWidget {
  final IconData icon;
  final Color? iconColor;
  final String title;
  final String subtitle;
  final VoidCallback onTap;

  const _HubCard({
    required this.icon,
    this.iconColor,
    required this.title,
    required this.subtitle,
    required this.onTap,
  });

  @override
  Widget build(BuildContext context) {
    return Card(
      child: InkWell(
        onTap: onTap,
        child: Padding(
          padding: const EdgeInsets.symmetric(vertical: 12, horizontal: 16),
          child: Row(
            children: [
              Icon(icon, size: 40, color: iconColor),
              const SizedBox(width: 16),
              Expanded(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Text(title, style: Theme.of(context).textTheme.titleMedium),
                    const SizedBox(height: 4),
                    Text(subtitle,
                        style: Theme.of(context).textTheme.bodySmall),
                  ],
                ),
              ),
              const Icon(Icons.chevron_right),
            ],
          ),
        ),
      ),
    );
  }
}
