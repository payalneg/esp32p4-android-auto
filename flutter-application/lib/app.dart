import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter_localizations/flutter_localizations.dart';

import 'ble/ble_proxy.dart';
import 'i18n/strings.dart';
import 'ui/settings_screen.dart';

class VescDisplayLiteApp extends StatefulWidget {
  const VescDisplayLiteApp({super.key});

  @override
  State<VescDisplayLiteApp> createState() => _VescDisplayLiteAppState();
}

class _VescDisplayLiteAppState extends State<VescDisplayLiteApp> {
  late final AppLifecycleListener _lifecycle;

  @override
  void initState() {
    super.initState();
    // The BLE stack runs in the foreground-service isolate and only pushes its
    // state on change, so a UI that was backgrounded (or killed and recreated)
    // can hold a stale snapshot. Re-pull on every return to the foreground —
    // see BleProxy.syncStatus().
    _lifecycle = AppLifecycleListener(
      onResume: () => unawaited(BleProxy.instance.syncStatus()),
    );
  }

  @override
  void dispose() {
    _lifecycle.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final locale = LocaleScope.of(context).locale;
    return MaterialApp(
      title: 'VESC Display Bridge',
      debugShowCheckedModeBanner: false,
      locale: locale,
      supportedLocales: supportedLocales,
      // App strings come from i18n/strings.dart; these cover the framework's
      // own widgets (date/time pickers, text-selection menu, scrollbar a11y
      // labels), which otherwise fall back to English regardless of locale.
      localizationsDelegates: const [
        GlobalMaterialLocalizations.delegate,
        GlobalWidgetsLocalizations.delegate,
        GlobalCupertinoLocalizations.delegate,
      ],
      theme: ThemeData(
        useMaterial3: true,
        colorScheme: ColorScheme.fromSeed(
          seedColor: const Color(0xFF1B6CFF),
          brightness: Brightness.dark,
        ),
      ),
      home: const SettingsScreen(),
    );
  }
}
