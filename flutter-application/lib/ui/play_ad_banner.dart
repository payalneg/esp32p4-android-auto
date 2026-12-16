import 'dart:async';

import 'package:flutter/foundation.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../i18n/strings.dart';

class PlayAdBanner extends StatefulWidget {
  const PlayAdBanner({super.key});

  @override
  State<PlayAdBanner> createState() => _PlayAdBannerState();
}

class _PlayAdBannerState extends State<PlayAdBanner> {
  static const _channel = MethodChannel('vesc.display/ads');

  /// Debug builds show a stub box instead of a real AdMob banner: nothing to
  /// load on an emulator, no consent form to click through. Release builds
  /// always use the real SDK. `--dart-define=REAL_ADS=true` disables the stub.
  static const _realAdsInDebug = bool.fromEnvironment('REAL_ADS');
  static bool get _stub => kDebugMode && !_realAdsInDebug;

  bool _eligible = false;
  bool _privacyOptions = false;
  bool _busy = false;
  int? _viewId;

  @override
  void initState() {
    super.initState();
    // Debug builds render a placeholder and never touch UMP or the ads SDK;
    // --dart-define=REAL_ADS=true opts out to exercise the real flow.
    if (_stub) return;
    _channel.setMethodCallHandler((call) async {
      if (mounted &&
          call.method == 'bannerUnavailable' &&
          call.arguments == _viewId) {
        setState(() => _eligible = false);
      }
    });
    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (mounted) unawaited(_update('prepare'));
    });
  }

  @override
  void dispose() {
    _channel.setMethodCallHandler(null);
    super.dispose();
  }

  Future<void> _update(String method) async {
    if (_stub || _busy) return;
    _busy = true;
    if (method == 'privacy') setState(() => _eligible = false);
    try {
      final result = await _channel.invokeMapMethod<String, bool>(method);
      if (!mounted || result == null) return;
      setState(() {
        _eligible = result['eligible'] == true;
        _privacyOptions = result['privacyOptions'] == true;
      });
    } on PlatformException {
      // Ads must never block app startup or access to the dashboard.
    } on MissingPluginException {
      // This build does not carry the SDK.
    } finally {
      _busy = false;
    }
  }

  @override
  Widget build(BuildContext context) {
    if (defaultTargetPlatform != TargetPlatform.android) {
      return const SizedBox.shrink();
    }
    if (_stub) {
      return SafeArea(
        top: false,
        child: Padding(
          padding: const EdgeInsets.only(top: 8, bottom: 4),
          child: Center(
            child: ConstrainedBox(
              constraints: const BoxConstraints(maxWidth: 320),
              child: Container(
                width: double.infinity,
                height: 50,
                margin: const EdgeInsets.symmetric(horizontal: 16),
                alignment: Alignment.center,
                decoration: BoxDecoration(
                  border: Border.all(
                    color: Theme.of(context).colorScheme.outline,
                    width: 1,
                  ),
                  borderRadius: BorderRadius.circular(4),
                  color: Theme.of(context)
                      .colorScheme
                      .surfaceContainerHighest
                      .withValues(alpha: 0.4),
                ),
                child: Text(
                  t(context, 'ads.stub'),
                  textAlign: TextAlign.center,
                  style: Theme.of(context).textTheme.labelSmall,
                ),
              ),
            ),
          ),
        ),
      );
    }
    if (!_eligible && !_privacyOptions) {
      return const SizedBox.shrink();
    }
    return SafeArea(
      top: false,
      child: LayoutBuilder(
        builder: (context, constraints) => Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            if (_eligible && constraints.maxWidth >= 320)
              Padding(
                padding: const EdgeInsets.only(top: 8, bottom: 4),
                child: SizedBox(
                  width: 320,
                  height: 50,
                  child: AndroidView(
                    viewType: 'vesc.display/banner',
                    onPlatformViewCreated: (id) => _viewId = id,
                  ),
                ),
              ),
            if (_privacyOptions)
              TextButton(
                onPressed: () => unawaited(_update('privacy')),
                child: Text(t(context, 'ads.privacy')),
              ),
          ],
        ),
      ),
    );
  }
}
