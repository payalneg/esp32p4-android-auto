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
  bool _eligible = false;
  bool _privacyOptions = false;
  bool _busy = false;
  int? _viewId;

  @override
  void initState() {
    super.initState();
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
    if (_busy) return;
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
    if (defaultTargetPlatform != TargetPlatform.android ||
        (!_eligible && !_privacyOptions)) {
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
