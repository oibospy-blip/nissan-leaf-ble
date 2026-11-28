import 'dart:async';
import 'dart:convert';
import 'dart:math' as math;

import 'package:fl_chart/fl_chart.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_blue_plus/flutter_blue_plus.dart';
import 'package:permission_handler/permission_handler.dart';

/// Nordic UART Service (NUS) — matches WROOM NimBLE firmware.
const String kNusService = '6e400001-b5a3-f393-e0a9-e50e24dcca9e';
const String kNusRx = '6e400002-b5a3-f393-e0a9-e50e24dcca9e'; // phone → device
const String kNusTx = '6e400003-b5a3-f393-e0a9-e50e24dcca9e'; // device → phone
const String kDeviceName = 'LEAF';

const Color kBg = Color(0xFF0F1410);
const Color kPanel = Color(0xFF182019);
const Color kInk = Color(0xFFE8F0E4);
const Color kMuted = Color(0xFF8A9A86);
const Color kSoc = Color(0xFF6DBF6A);
const Color kSoh = Color(0xFFC4B06A);
const Color kAmp = Color(0xFF6AA7C4);
const Color kLine = Color(0xFF2A352C);
const Color kOk = Color(0xFF9FD89A);
const Color kWait = Color(0xFFC47A5A);

void main() {
  WidgetsFlutterBinding.ensureInitialized();
  SystemChrome.setSystemUIOverlayStyle(
    const SystemUiOverlayStyle(
      statusBarColor: Colors.transparent,
      statusBarIconBrightness: Brightness.light,
    ),
  );
  runApp(const LeafBleApp());
}

class LeafBleApp extends StatelessWidget {
  const LeafBleApp({super.key});

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      title: 'LEAF',
      debugShowCheckedModeBanner: false,
      theme: ThemeData(
        brightness: Brightness.dark,
        scaffoldBackgroundColor: kBg,
        colorScheme: const ColorScheme.dark(
          primary: kSoc,
          surface: kPanel,
          onSurface: kInk,
        ),
        useMaterial3: true,
      ),
      home: const DashboardPage(),
    );
  }
}

class Telemetry {
  double? soc;
  double? soh;
  int? rx;
  double? packV;
  double? packA;
  List<String> ids;
  String raw;
  DateTime at;

  Telemetry({
    this.soc,
    this.soh,
    this.rx,
    this.packV,
    this.packA,
    List<String>? ids,
    this.raw = '',
    DateTime? at,
  })  : ids = ids ?? const [],
        at = at ?? DateTime.now();

  /// Parse `SOC=74.8 SOH=92 RX=174 V=360.0 A=-12.3 IDS=55B,5BC`
  /// Missing keys stay null; sentinel negatives (-1 / -999) → null.
  factory Telemetry.parse(String line) {
    final map = <String, String>{};
    for (final part in line.trim().split(RegExp(r'\s+'))) {
      final i = part.indexOf('=');
      if (i <= 0) continue;
      map[part.substring(0, i).toUpperCase()] = part.substring(i + 1);
    }
    double? f(String k, {double? nullBelow}) {
      final s = map[k];
      if (s == null) return null;
      final v = double.tryParse(s);
      if (v == null) return null;
      if (nullBelow != null && v <= nullBelow) return null;
      return v;
    }

    final idsRaw = map['IDS'] ?? map['ID'];
    return Telemetry(
      soc: f('SOC', nullBelow: -0.5),
      soh: f('SOH', nullBelow: -0.5),
      rx: int.tryParse(map['RX'] ?? ''),
      packV: f('V', nullBelow: -0.5),
      packA: f('A', nullBelow: -500),
      ids: (idsRaw == null || idsRaw == '-' || idsRaw.isEmpty)
          ? const []
          : idsRaw.split(',').where((e) => e.isNotEmpty).toList(),
      raw: line.trim(),
    );
  }
}

class HistPoint {
  final DateTime t;
  final double v;
  HistPoint(this.t, this.v);
}

class DashboardPage extends StatefulWidget {
  const DashboardPage({super.key});

  @override
  State<DashboardPage> createState() => _DashboardPageState();
}

class _DashboardPageState extends State<DashboardPage> {
  BluetoothDevice? _device;
  StreamSubscription<List<int>>? _notifySub;
  StreamSubscription<BluetoothConnectionState>? _connSub;
  StreamSubscription<List<ScanResult>>? _scanSub;

  bool _scanning = false;
  bool _connecting = false;
  bool _connected = false;
  String _status = 'Tap Connect to find LEAF';
  Telemetry _tel = Telemetry();
  final List<HistPoint> _socHist = [];
  final List<HistPoint> _vHist = [];
  final List<HistPoint> _aHist = [];
  static const int _histCap = 3600; // ~60 min @ 1 Hz

  @override
  void dispose() {
    _notifySub?.cancel();
    _connSub?.cancel();
    _scanSub?.cancel();
    FlutterBluePlus.stopScan();
    _device?.disconnect();
    super.dispose();
  }

  Future<bool> _ensurePerms() async {
    if (await FlutterBluePlus.isSupported == false) {
      setState(() => _status = 'BLE not supported on this device');
      return false;
    }
    final req = <Permission>[
      Permission.bluetoothScan,
      Permission.bluetoothConnect,
      Permission.locationWhenInUse,
    ];
    final statuses = await req.request();
    final ok = statuses.values.every(
      (s) => s.isGranted || s.isLimited || s.isProvisional,
    );
    if (!ok) {
      setState(() => _status = 'Bluetooth / location permission denied');
      return false;
    }
    if (FlutterBluePlus.adapterStateNow != BluetoothAdapterState.on) {
      try {
        await FlutterBluePlus.turnOn();
      } catch (_) {}
      await FlutterBluePlus.adapterState
          .where((s) => s == BluetoothAdapterState.on)
          .first
          .timeout(const Duration(seconds: 8), onTimeout: () => BluetoothAdapterState.off);
      if (FlutterBluePlus.adapterStateNow != BluetoothAdapterState.on) {
        setState(() => _status = 'Turn on Bluetooth');
        return false;
      }
    }
    return true;
  }

  Future<void> connectLeaf() async {
    if (_connected || _connecting || _scanning) {
      await disconnect();
      return;
    }
    if (!await _ensurePerms()) return;

    setState(() {
      _scanning = true;
      _connecting = false;
      _status = 'Scanning for LEAF…';
    });

    try {
      await FlutterBluePlus.stopScan();
      BluetoothDevice? found;

      final completer = Completer<BluetoothDevice?>();
      _scanSub?.cancel();
      _scanSub = FlutterBluePlus.onScanResults.listen((results) {
        for (final r in results) {
          final name = r.advertisementData.advName.isNotEmpty
              ? r.advertisementData.advName
              : r.device.platformName;
          if (name.toUpperCase() == kDeviceName) {
            if (!completer.isCompleted) completer.complete(r.device);
            break;
          }
        }
      });

      await FlutterBluePlus.startScan(
        withServices: [Guid(kNusService)],
        timeout: const Duration(seconds: 12),
      );
      // Also scan without filter — some stacks omit service UUID in adv
      await Future<void>.delayed(const Duration(milliseconds: 200));
      if (!completer.isCompleted) {
        await FlutterBluePlus.stopScan();
        await FlutterBluePlus.startScan(timeout: const Duration(seconds: 10));
      }

      found = await completer.future.timeout(
        const Duration(seconds: 14),
        onTimeout: () => null,
      );
      await FlutterBluePlus.stopScan();
      await _scanSub?.cancel();
      _scanSub = null;

      if (found == null) {
        setState(() {
          _scanning = false;
          _status = 'LEAF not found — is WROOM powered / advertising?';
        });
        return;
      }

      setState(() {
        _scanning = false;
        _connecting = true;
        _status = 'Connecting to ${found!.platformName}…';
      });

      _device = found;
      await found.connect(license: License.nonprofit, autoConnect: false, mtu: 185);

      _connSub?.cancel();
      _connSub = found.connectionState.listen((s) {
        final up = s == BluetoothConnectionState.connected;
        if (!up && _connected) {
          setState(() {
            _connected = false;
            _status = 'Disconnected';
          });
        }
      });

      final services = await found.discoverServices();
      BluetoothCharacteristic? tx;
      for (final s in services) {
        if (s.uuid == Guid(kNusService)) {
          for (final c in s.characteristics) {
            if (c.uuid == Guid(kNusTx)) tx = c;
          }
        }
      }
      if (tx == null) {
        await found.disconnect();
        setState(() {
          _connecting = false;
          _status = 'NUS TX characteristic missing';
        });
        return;
      }

      await tx.setNotifyValue(true);
      _notifySub?.cancel();
      _notifySub = tx.onValueReceived.listen(_onNotify);
      // Some stacks need CCCD write via setNotifyValue only — already done.

      setState(() {
        _connecting = false;
        _connected = true;
        _status = 'Connected · waiting for 1 Hz NUS…';
      });
    } catch (e) {
      setState(() {
        _scanning = false;
        _connecting = false;
        _connected = false;
        _status = 'Connect failed: $e';
      });
    }
  }

  void _onNotify(List<int> value) {
    if (value.isEmpty) return;
    String line;
    try {
      line = utf8.decode(value, allowMalformed: true).trim();
    } catch (_) {
      line = String.fromCharCodes(value).trim();
    }
    if (line.isEmpty) return;
    final t = Telemetry.parse(line);
    final now = t.at;
    void push(List<HistPoint> h, double? v) {
      if (v == null) return;
      h.add(HistPoint(now, v));
      if (h.length > _histCap) h.removeRange(0, h.length - _histCap);
    }

    push(_socHist, t.soc);
    push(_vHist, t.packV);
    push(_aHist, t.packA);
    setState(() {
      _tel = t;
      _status = 'Live · ${now.hour.toString().padLeft(2, '0')}:'
          '${now.minute.toString().padLeft(2, '0')}:'
          '${now.second.toString().padLeft(2, '0')}';
    });
  }

  Future<void> disconnect() async {
    await _notifySub?.cancel();
    _notifySub = null;
    await _connSub?.cancel();
    _connSub = null;
    await FlutterBluePlus.stopScan();
    try {
      await _device?.disconnect();
    } catch (_) {}
    setState(() {
      _device = null;
      _scanning = false;
      _connecting = false;
      _connected = false;
      _status = 'Disconnected';
    });
  }

  String _fmt(double? v, int d, [String u = '']) {
    if (v == null) return '—';
    return '${v.toStringAsFixed(d)}$u';
  }

  @override
  Widget build(BuildContext context) {
    final busy = _scanning || _connecting;
    final btnLabel = _connected
        ? 'Disconnect'
        : (busy ? 'Working…' : 'Connect LEAF');

    return Scaffold(
      body: Container(
        decoration: const BoxDecoration(
          gradient: RadialGradient(
            center: Alignment(0, -1.1),
            radius: 1.2,
            colors: [Color(0xFF1C2A1E), kBg],
          ),
        ),
        child: SafeArea(
          child: ListView(
            padding: const EdgeInsets.fromLTRB(16, 12, 16, 28),
            children: [
              const Text(
                'LEAF',
                textAlign: TextAlign.center,
                style: TextStyle(
                  fontSize: 42,
                  fontWeight: FontWeight.w700,
                  letterSpacing: 10,
                  color: kInk,
                ),
              ),
              const SizedBox(height: 4),
              const Text(
                'ZE1 EV-CAN · BLE Nordic UART',
                textAlign: TextAlign.center,
                style: TextStyle(color: kMuted, fontSize: 14),
              ),
              const SizedBox(height: 12),
              Center(
                child: FilledButton(
                  onPressed: busy && !_connected ? null : connectLeaf,
                  style: FilledButton.styleFrom(
                    backgroundColor: _connected ? kWait : const Color(0xFF1E2E20),
                    foregroundColor: kInk,
                    side: const BorderSide(color: Color(0xFF3A5A3A)),
                    padding: const EdgeInsets.symmetric(horizontal: 22, vertical: 12),
                  ),
                  child: Text(btnLabel),
                ),
              ),
              const SizedBox(height: 8),
              Text(
                _status,
                textAlign: TextAlign.center,
                style: const TextStyle(color: kMuted, fontSize: 13),
              ),
              const SizedBox(height: 16),
              _card(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Row(
                      children: [
                        const Text('Raw CAN / NUS',
                            style: TextStyle(
                                fontWeight: FontWeight.w700, fontSize: 15)),
                        const Spacer(),
                        _badge(
                          _connected ? 'RX ${_tel.rx ?? 0}' : 'offline',
                          ok: _connected && (_tel.rx ?? 0) > 0,
                        ),
                      ],
                    ),
                    const SizedBox(height: 8),
                    _kv('RX total', '${_tel.rx ?? '—'}'),
                    _kv(
                      'Recent IDs',
                      _tel.ids.isEmpty ? '—' : _tel.ids.join(' '),
                    ),
                    _kv('Last line', _tel.raw.isEmpty ? '—' : _tel.raw),
                  ],
                ),
              ),
              const SizedBox(height: 12),
              Row(
                children: [
                  Expanded(
                    child: _metricCard(
                      'SOC (0x55B)',
                      _fmt(_tel.soc, 1, '%'),
                      kSoc,
                      big: true,
                    ),
                  ),
                  const SizedBox(width: 12),
                  Expanded(
                    child: _metricCard(
                      'SOH (0x5BC)',
                      _fmt(_tel.soh, 0, '%'),
                      kSoh,
                      big: true,
                    ),
                  ),
                ],
              ),
              const SizedBox(height: 12),
              Row(
                children: [
                  Expanded(
                    child: _metricCard('Pack V', _fmt(_tel.packV, 1, ' V'), kInk),
                  ),
                  const SizedBox(width: 10),
                  Expanded(
                    child: _metricCard('Pack A', _fmt(_tel.packA, 1, ' A'), kAmp),
                  ),
                  const SizedBox(width: 10),
                  Expanded(
                    child: _metricCard(
                      'Pack kW',
                      (_tel.packV != null && _tel.packA != null)
                          ? _fmt(_tel.packV! * _tel.packA! / 1000.0, 1, ' kW')
                          : '—',
                      kInk,
                    ),
                  ),
                ],
              ),
              const SizedBox(height: 12),
              _chartCard('SOC history (~60 min)', _socHist, kSoc, 0, 100, '%'),
              const SizedBox(height: 12),
              _chartCard('Pack voltage (V)', _vHist, kOk, 200, 420, 'V'),
              const SizedBox(height: 12),
              _chartCard('Pack current (A)', _aHist, kAmp, -200, 200, 'A'),
              const SizedBox(height: 18),
              const Text(
                'Expect 1 Hz lines: SOC=… SOH=… RX=… V=… A=… IDS=…',
                textAlign: TextAlign.center,
                style: TextStyle(color: kMuted, fontSize: 12),
              ),
            ],
          ),
        ),
      ),
    );
  }

  Widget _badge(String text, {required bool ok}) {
    return Container(
      padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 3),
      decoration: BoxDecoration(
        borderRadius: BorderRadius.circular(999),
        border: Border.all(color: ok ? const Color(0xFF3A5A3A) : kLine),
      ),
      child: Text(
        text,
        style: TextStyle(
          fontSize: 12,
          color: ok ? kOk : kWait,
          fontWeight: FontWeight.w600,
        ),
      ),
    );
  }

  Widget _kv(String k, String v) {
    return Padding(
      padding: const EdgeInsets.symmetric(vertical: 5),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Expanded(child: Text(k, style: const TextStyle(color: kMuted, fontSize: 13))),
          const SizedBox(width: 8),
          Flexible(
            child: Text(
              v,
              textAlign: TextAlign.right,
              style: const TextStyle(
                fontWeight: FontWeight.w600,
                fontSize: 13,
                color: kInk,
              ),
            ),
          ),
        ],
      ),
    );
  }

  Widget _card({required Widget child}) {
    return Container(
      width: double.infinity,
      padding: const EdgeInsets.fromLTRB(14, 12, 14, 12),
      decoration: BoxDecoration(
        color: kPanel,
        borderRadius: BorderRadius.circular(14),
        border: Border.all(color: kLine),
      ),
      child: child,
    );
  }

  Widget _metricCard(String label, String value, Color valueColor,
      {bool big = false}) {
    return _card(
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Text(
            label.toUpperCase(),
            style: const TextStyle(
              color: kMuted,
              fontSize: 11,
              letterSpacing: 1.1,
            ),
          ),
          const SizedBox(height: 4),
          Text(
            value,
            style: TextStyle(
              color: valueColor,
              fontSize: big ? 36 : 22,
              fontWeight: FontWeight.w700,
              height: 1.05,
            ),
          ),
        ],
      ),
    );
  }

  Widget _chartCard(
    String title,
    List<HistPoint> pts,
    Color color,
    double ymin,
    double ymax,
    String unit,
  ) {
    return _card(
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Text(title,
              style: const TextStyle(fontWeight: FontWeight.w700, fontSize: 15)),
          const SizedBox(height: 8),
          SizedBox(
            height: 160,
            child: pts.length < 2
                ? Center(
                    child: Text(
                      pts.isEmpty
                          ? 'Waiting for samples…'
                          : 'Need 1 more sample…',
                      style: const TextStyle(color: kMuted),
                    ),
                  )
                : LineChart(
                    LineChartData(
                      minY: ymin,
                      maxY: ymax,
                      minX: 0,
                      maxX: (pts.length - 1).toDouble(),
                      clipData: const FlClipData.all(),
                      gridData: FlGridData(
                        show: true,
                        drawVerticalLine: false,
                        horizontalInterval: math.max(1, (ymax - ymin) / 4),
                        getDrawingHorizontalLine: (v) => FlLine(
                          color: const Color(0xFF243024),
                          strokeWidth: 1,
                        ),
                      ),
                      titlesData: FlTitlesData(
                        topTitles: const AxisTitles(
                            sideTitles: SideTitles(showTitles: false)),
                        rightTitles: const AxisTitles(
                            sideTitles: SideTitles(showTitles: false)),
                        bottomTitles: const AxisTitles(
                            sideTitles: SideTitles(showTitles: false)),
                        leftTitles: AxisTitles(
                          sideTitles: SideTitles(
                            showTitles: true,
                            reservedSize: 36,
                            getTitlesWidget: (v, m) => Text(
                              '${v.toStringAsFixed(0)}$unit',
                              style: const TextStyle(
                                  color: Color(0xFF6F7F6C), fontSize: 10),
                            ),
                          ),
                        ),
                      ),
                      borderData: FlBorderData(show: false),
                      lineBarsData: [
                        LineChartBarData(
                          spots: [
                            for (var i = 0; i < pts.length; i++)
                              FlSpot(i.toDouble(), pts[i].v.clamp(ymin, ymax)),
                          ],
                          isCurved: false,
                          color: color,
                          barWidth: 2,
                          dotData: const FlDotData(show: false),
                          belowBarData: BarAreaData(show: false),
                        ),
                      ],
                    ),
                  ),
          ),
        ],
      ),
    );
  }
}
