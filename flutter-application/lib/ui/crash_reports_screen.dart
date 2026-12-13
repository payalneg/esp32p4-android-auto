/// Browse, preview, share (e.g. email), and delete persistent crash reports
/// stored by the head unit in /vescfs/crashes/.
///
/// Each crash produces a human-readable `.txt` report (metadata, panic
/// registers, and previous-boot log tail) plus an optional `.elf` coredump
/// when the board has the 64 KB `coredump` partition.
library;

import 'dart:convert';

import 'package:flutter/material.dart';

import '../ble/ble_proxy.dart';
import '../ble/file_ops.dart';
import '../diagnostics/problem_report.dart';
import '../i18n/strings.dart';

class _CrashPair {
  final RemoteEntry txt;
  final RemoteEntry? elf;

  const _CrashPair({required this.txt, this.elf});

  String get stem => txt.name.endsWith('.txt')
      ? txt.name.substring(0, txt.name.length - 4)
      : txt.name;
}

class CrashReportsScreen extends StatefulWidget {
  const CrashReportsScreen({super.key});

  @override
  State<CrashReportsScreen> createState() => _CrashReportsScreenState();
}

class _CrashReportsScreenState extends State<CrashReportsScreen> {
  List<_CrashPair> _items = const [];
  bool _loading = true;
  bool _busy = false;
  String? _error;

  @override
  void initState() {
    super.initState();
    _load();
  }

  Future<void> _load() async {
    setState(() {
      _loading = true;
      _error = null;
    });
    try {
      final listing =
          await FileManagerProxy.instance.listDir(FileOps.crashReportsDir);
      final byName = <String, RemoteEntry>{
        for (final e in listing.entries)
          if (!e.isDir) e.name: e,
      };
      final txts = byName.values
          .where((e) => e.name.endsWith('.txt'))
          .toList()
        ..sort((a, b) => b.name.compareTo(a.name)); // newest first
      final pairs = <_CrashPair>[
        for (final txt in txts)
          _CrashPair(
            txt: txt,
            elf: byName['${txt.name.substring(0, txt.name.length - 4)}.elf'],
          ),
      ];
      if (mounted) {
        setState(() {
          _items = pairs;
          _loading = false;
        });
      }
    } on FileOpException catch (e) {
      if (!mounted) return;
      // Directory hasn't been created yet (no crashes recorded).
      if (e.key == 'files.err.noent') {
        setState(() {
          _items = const [];
          _loading = false;
        });
      } else {
        setState(() {
          _error = t(context, e.key);
          _loading = false;
        });
      }
    } on Object catch (e) {
      if (mounted) {
        setState(() {
          _error = '$e';
          _loading = false;
        });
      }
    }
  }

  Future<void> _preview(_CrashPair pair) async {
    if (_busy) return;
    setState(() => _busy = true);
    try {
      final bytes = await FileManagerProxy.instance
          .downloadFile('${FileOps.crashReportsDir}/${pair.txt.name}');
      final text = utf8.decode(bytes, allowMalformed: true);
      if (!mounted) return;
      await Navigator.push(
        context,
        MaterialPageRoute(
          builder: (_) => _CrashPreviewScreen(
            title: pair.stem,
            text: text,
            onShare: () => _share(pair),
          ),
        ),
      );
    } on Object catch (e) {
      if (mounted) {
        ScaffoldMessenger.of(context).showSnackBar(
          SnackBar(content: Text('${t(context, 'crashes.err')}$e')),
        );
      }
    } finally {
      if (mounted) setState(() => _busy = false);
    }
  }

  Future<void> _share(_CrashPair pair) async {
    if (_busy) return;
    setState(() => _busy = true);
    try {
      await ProblemReport.shareCrashReport(
        txtName: pair.txt.name,
        elfName: pair.elf?.name,
      );
    } on Object catch (e) {
      if (mounted) {
        ScaffoldMessenger.of(context).showSnackBar(
          SnackBar(content: Text('${t(context, 'crashes.err')}$e')),
        );
      }
    } finally {
      if (mounted) setState(() => _busy = false);
    }
  }

  Future<void> _delete(_CrashPair pair) async {
    if (_busy) return;
    setState(() => _busy = true);
    try {
      await FileManagerProxy.instance
          .deleteEntry('${FileOps.crashReportsDir}/${pair.txt.name}');
      if (pair.elf != null) {
        try {
          await FileManagerProxy.instance
              .deleteEntry('${FileOps.crashReportsDir}/${pair.elf!.name}');
        } on Object catch (_) {}
      }
      await _load();
    } on Object catch (e) {
      if (mounted) {
        ScaffoldMessenger.of(context).showSnackBar(
          SnackBar(content: Text('${t(context, 'crashes.err')}$e')),
        );
      }
    } finally {
      if (mounted) setState(() => _busy = false);
    }
  }

  Future<void> _deleteAll() async {
    if (_busy || _items.isEmpty) return;
    final ok = await showDialog<bool>(
      context: context,
      builder: (ctx) => AlertDialog(
        title: Text(t(context, 'crashes.clear.title')),
        content: Text(t(context, 'crashes.clear.body')),
        actions: [
          TextButton(
            onPressed: () => Navigator.pop(ctx, false),
            child: Text(t(context, 'home.forget.cancel')),
          ),
          FilledButton(
            onPressed: () => Navigator.pop(ctx, true),
            child: Text(t(context, 'crashes.clear.ok')),
          ),
        ],
      ),
    );
    if (ok != true) return;
    setState(() => _busy = true);
    try {
      for (final pair in List<_CrashPair>.from(_items)) {
        await FileManagerProxy.instance
            .deleteEntry('${FileOps.crashReportsDir}/${pair.txt.name}');
        if (pair.elf != null) {
          try {
            await FileManagerProxy.instance
                .deleteEntry('${FileOps.crashReportsDir}/${pair.elf!.name}');
          } on Object catch (_) {}
        }
      }
      await _load();
    } on Object catch (e) {
      if (mounted) {
        ScaffoldMessenger.of(context).showSnackBar(
          SnackBar(content: Text('${t(context, 'crashes.err')}$e')),
        );
      }
    } finally {
      if (mounted) setState(() => _busy = false);
    }
  }

  static String _fmtBytes(int b) {
    if (b >= 1024) return '${(b / 1024).toStringAsFixed(1)} KB';
    return '$b B';
  }

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      appBar: AppBar(
        title: Text(t(context, 'crashes.title')),
        actions: [
          if (_items.isNotEmpty)
            IconButton(
              icon: const Icon(Icons.delete_sweep_outlined),
              tooltip: t(context, 'crashes.clear.title'),
              onPressed: _busy ? null : _deleteAll,
            ),
          IconButton(
            icon: const Icon(Icons.refresh),
            onPressed: (_loading || _busy) ? null : _load,
          ),
        ],
      ),
      body: Column(
        children: [
          if (_busy) const LinearProgressIndicator(minHeight: 2),
          if (!_loading)
            Padding(
              padding: const EdgeInsets.fromLTRB(16, 8, 16, 0),
              child: Align(
                alignment: Alignment.centerLeft,
                child: Text(
                  tf(context, 'home.crashes.status', <String, Object?>{
                    'n': _items.length,
                    'core': _items.any((p) => p.elf != null)
                        ? t(context, 'crashes.core.yes')
                        : t(context, 'crashes.core.no'),
                  }),
                  style: Theme.of(context).textTheme.bodySmall,
                ),
              ),
            ),
          Expanded(child: _buildBody(context)),
        ],
      ),
    );
  }

  Widget _buildBody(BuildContext context) {
    if (_loading) {
      return const Center(child: CircularProgressIndicator());
    }
    if (_error != null) {
      return Center(
        child: Padding(
          padding: const EdgeInsets.all(24),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            children: [
              Text(_error!, textAlign: TextAlign.center),
              const SizedBox(height: 12),
              FilledButton(
                onPressed: _load,
                child: Text(t(context, 'crashes.retry')),
              ),
            ],
          ),
        ),
      );
    }
    if (_items.isEmpty) {
      return Center(
        child: Padding(
          padding: const EdgeInsets.all(24),
          child: Column(
            mainAxisSize: MainAxisSize.min,
            children: [
              Icon(Icons.check_circle_outline,
                  size: 48, color: Theme.of(context).colorScheme.primary),
              const SizedBox(height: 12),
              Text(t(context, 'crashes.empty'), textAlign: TextAlign.center),
            ],
          ),
        ),
      );
    }
    return ListView.builder(
      padding: const EdgeInsets.all(12),
      itemCount: _items.length,
      itemBuilder: (ctx, i) {
        final pair = _items[i];
        final subtitle = pair.elf != null
            ? '${_fmtBytes(pair.txt.size)} + ELF ${_fmtBytes(pair.elf!.size)}'
            : _fmtBytes(pair.txt.size);
        return Card(
          child: ListTile(
            leading: Icon(
              pair.elf != null ? Icons.bug_report : Icons.warning_amber,
              color: Colors.orange,
            ),
            title: Text(pair.stem),
            subtitle: Text(subtitle),
            onTap: _busy ? null : () => _preview(pair),
            trailing: Row(
              mainAxisSize: MainAxisSize.min,
              children: [
                IconButton(
                  icon: const Icon(Icons.share_outlined),
                  tooltip: t(context, 'crashes.share'),
                  onPressed: _busy ? null : () => _share(pair),
                ),
                IconButton(
                  icon: const Icon(Icons.delete_outline),
                  tooltip: t(context, 'crashes.delete'),
                  onPressed: _busy ? null : () => _delete(pair),
                ),
              ],
            ),
          ),
        );
      },
    );
  }
}

class _CrashPreviewScreen extends StatelessWidget {
  final String title;
  final String text;
  final VoidCallback onShare;

  const _CrashPreviewScreen({
    required this.title,
    required this.text,
    required this.onShare,
  });

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      appBar: AppBar(
        title: Text(title),
        actions: [
          IconButton(
            icon: const Icon(Icons.share_outlined),
            tooltip: t(context, 'crashes.share'),
            onPressed: onShare,
          ),
        ],
      ),
      body: SingleChildScrollView(
        padding: const EdgeInsets.all(12),
        child: SelectableText(
          text,
          style: const TextStyle(fontFamily: 'monospace', fontSize: 12),
        ),
      ),
    );
  }
}
