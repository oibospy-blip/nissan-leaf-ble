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
const String kAppVersion = '1.1.1';

enum RaceKind { none, zero100, eighty120 }

enum RacePhase { idle, armed, running, done, aborted }

class RaceResult {
  final RaceKind kind;
  final double seconds;
  final DateTime at;
  RaceResult(this.kind, this.seconds, this.at);

  String get label => kind == RaceKind.zero100 ? '0–100' : '80–120';
}

const Color kBg = Color(0xFF0F1410);
const Color kPanel = Color(0xFF182019);
const Color kInk = Color(0xFFE8F0E4);
const Color kMuted = Color(0xFF8A9A86);
const Color kSoc = Color(0xFF6DBF6A);
const Color kSoh = Color(0xFFC4B06A);
const Color kHx = Color(0xFF9BB7D4);
const Color kSpd = Color(0xFFD4A574);
const Color kAmp = Color(0xFF6AA7C4);
const Color kLine = Color(0xFF2A352C);
const Color kOk = Color(0xFF9FD89A);
const Color kWait = Color(0xFFC47A5A);
const Color kCellLo = Color(0xFFC47A5A);
const Color kCellMid = Color(0xFF6DBF6A);
const Color kCellHi = Color(0xFFC4B06A);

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
  double? hx;
  double? ah;
  double? ahr;
  double? speed;
  double? tMin;
  double? tMax;
  double? tAvg;
  int? rx;
  double? packV;
  double? packA;
  double? packKw;
  List<String> ids;
  String raw;
  DateTime at;

  Telemetry({
    this.soc,
    this.soh,
    this.hx,
    this.ah,
    this.ahr,
    this.speed,
    this.tMin,
    this.tMax,
    this.tAvg,
    this.rx,
    this.packV,
    this.packA,
    this.packKw,
    List<String>? ids,
    this.raw = '',
    DateTime? at,
  })  : ids = ids ?? const [],
        at = at ?? DateTime.now();

  /// Parse stable KEY=value NUS line. Sentinels -1 / -999 → null.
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
    final v = f('V', nullBelow: -0.5);
    final a = f('A', nullBelow: -500);
    final kw = f('KW', nullBelow: -500) ??
        ((v != null && a != null) ? v * a / 1000.0 : null);
    return Telemetry(
      soc: f('SOC', nullBelow: -0.5),
      soh: f('SOH', nullBelow: -0.5),
      hx: f('HX', nullBelow: -0.5),
      ah: f('AH', nullBelow: -0.5),
      ahr: f('AHR', nullBelow: -0.5),
      speed: f('SPD', nullBelow: -0.5),
      tMin: f('TMIN', nullBelow: -50),
      tMax: f('TMAX', nullBelow: -50),
      tAvg: f('TAVG', nullBelow: -50),
      rx: int.tryParse(map['RX'] ?? ''),
      packV: v,
      packA: a,
      packKw: kw,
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
  BluetoothCharacteristic? _rxChar;
  StreamSubscription<List<int>>? _notifySub;
  StreamSubscription<BluetoothConnectionState>? _connSub;
  StreamSubscription<List<ScanResult>>? _scanSub;

  bool _scanning = false;
  bool _connecting = false;
  bool _connected = false;
  bool _busy = false;
  bool _needSettings = false;
  int _seenDevices = 0;
  String _canMode = 'listen';
  String _status = 'Tap Connect LEAF (v$kAppVersion)';
  Telemetry _tel = Telemetry();
  final List<HistPoint> _socHist = [];
  final List<HistPoint> _spdHist = [];
  final List<HistPoint> _aHist = [];
  final List<int?> _cells = List<int?>.filled(96, null);
  int? _cellMin;
  int? _cellMax;
  int? _cellDv;
  int _cellChunks = 0;
  static const int _histCap = 3600; // ~60 min @ 1 Hz

  // 0–100 / 80–120 race timers (APK stopwatch from SPD NUS samples)
  RaceKind _raceKind = RaceKind.none;
  RacePhase _racePhase = RacePhase.idle;
  DateTime? _raceStartAt;
  double? _raceElapsed; // live while running; final when done
  RaceResult? _lastRace;
  bool _raceSawBelowGate = false; // must be below start gate before launch
  Timer? _raceUiTick;
  Timer? _raceTimeout;
  static const double _kZeroGate = 2.0; // ≤2 km/h = stationary for 0–100
  static const double _kMoveGate = 2.0; // >2 km/h starts 0–100
  static const Duration _kRaceTimeout = Duration(seconds: 90);

  void _setStatus(String s) {
    if (!mounted) return;
    setState(() => _status = s);
  }

  @override
  void dispose() {
    _raceUiTick?.cancel();
    _raceTimeout?.cancel();
    _notifySub?.cancel();
    _connSub?.cancel();
    _scanSub?.cancel();
    FlutterBluePlus.stopScan();
    _device?.disconnect();
    super.dispose();
  }

  bool _isLeafName(String? name) {
    if (name == null || name.isEmpty) return false;
    final n = name.trim().toUpperCase();
    return n == kDeviceName || n.contains('LEAF');
  }

  bool _resultIsLeaf(ScanResult r) {
    if (_isLeafName(r.advertisementData.advName)) return true;
    if (_isLeafName(r.device.platformName)) return true;
    if (_isLeafName(r.device.advName)) return true;
    for (final u in r.advertisementData.serviceUuids) {
      if (u == Guid(kNusService)) return true;
    }
    return false;
  }

  Future<void> _sendCmd(String cmd, {String? status}) async {
    final rx = _rxChar;
    if (!_connected || rx == null) {
      _setStatus('Not connected — connect LEAF first');
      return;
    }
    try {
      await rx.write(utf8.encode(cmd), withoutResponse: true);
      if (status != null) _setStatus(status);
    } catch (e) {
      _setStatus('Send failed: $e');
    }
  }

  bool _permOk(PermissionStatus? s) {
    if (s == null) return true;
    return s.isGranted || s.isLimited || s.isProvisional;
  }

  Future<bool> _requestOne(Permission p, String label) async {
    var s = await p.status;
    if (_permOk(s)) return true;
    if (s.isPermanentlyDenied || s.isRestricted) {
      setState(() {
        _needSettings = true;
        _status =
            '$label blocked (permanently). Phone: Settings → Apps → LEAF → Permissions → Nearby devices / Bluetooth / Location = Allow';
      });
      return false;
    }
    _setStatus('Allow: $label');
    s = await p.request();
    if (_permOk(s)) return true;
    setState(() {
      _needSettings = s.isPermanentlyDenied || s.isRestricted || s.isDenied;
      _status = s.isPermanentlyDenied
          ? '$label permanently denied. Tap Open settings → Nearby devices = Allow, then Connect again.'
          : '$label denied. Tap Connect again and choose Allow (Zezwól) — not Deny.';
    });
    return false;
  }

  Future<bool> _ensurePerms() async {
    setState(() => _needSettings = false);
    _setStatus('Checking BLE support…');
    if (await FlutterBluePlus.isSupported == false) {
      _setStatus('BLE not supported on this phone');
      return false;
    }

    if (!await _requestOne(
        Permission.bluetoothScan, 'Nearby devices (Bluetooth scan)')) {
      return false;
    }
    if (!await _requestOne(
        Permission.bluetoothConnect, 'Nearby devices (Bluetooth connect)')) {
      return false;
    }
    final loc = await Permission.locationWhenInUse.status;
    if (!_permOk(loc) && !loc.isPermanentlyDenied) {
      _setStatus('Allow Location (needed for BLE scan on some Androids)…');
      final after = await Permission.locationWhenInUse.request();
      if (!_permOk(after) && after.isPermanentlyDenied) {
        _setStatus('Location denied — continuing with Nearby devices only…');
      }
    }

    _setStatus('Checking phone Bluetooth is ON…');
    BluetoothAdapterState state = FlutterBluePlus.adapterStateNow;
    try {
      state = await FlutterBluePlus.adapterState.first
          .timeout(const Duration(seconds: 2));
    } catch (_) {}

    if (state != BluetoothAdapterState.on) {
      _setStatus('Turning Bluetooth on…');
      try {
        await FlutterBluePlus.turnOn(timeout: 20);
      } catch (e) {
        setState(() {
          _needSettings = true;
          _status =
              'Phone Bluetooth is OFF. Enable Bluetooth in Settings (not Wi‑Fi LEAF), then Connect. ($e)';
        });
        return false;
      }
      try {
        state = await FlutterBluePlus.adapterState
            .where((s) => s == BluetoothAdapterState.on)
            .first
            .timeout(const Duration(seconds: 12));
      } catch (_) {
        state = FlutterBluePlus.adapterStateNow;
      }
      if (state != BluetoothAdapterState.on) {
        setState(() {
          _needSettings = true;
          _status =
              'Bluetooth still OFF. Settings → Bluetooth = ON, then tap Connect LEAF.';
        });
        return false;
      }
    }
    _setStatus('Bluetooth ON · starting scan…');
    return true;
  }

  Future<void> onConnectPressed() async {
    if (_busy) {
      _setStatus('Canceling…');
      await disconnect();
      return;
    }
    if (_connected) {
      await disconnect();
      return;
    }
    await connectLeaf();
  }

  Future<void> connectLeaf() async {
    setState(() {
      _busy = true;
      _scanning = true;
      _connecting = false;
      _seenDevices = 0;
      _status = 'Connect tapped · preparing…';
    });

    try {
      if (!await _ensurePerms()) {
        setState(() {
          _busy = false;
          _scanning = false;
        });
        return;
      }

      await FlutterBluePlus.stopScan();
      await Future<void>.delayed(const Duration(milliseconds: 150));

      final completer = Completer<BluetoothDevice>();
      final seen = <String>{};

      _scanSub?.cancel();
      _scanSub = FlutterBluePlus.onScanResults.listen((results) {
        if (!mounted) return;
        for (final r in results) {
          final id = r.device.remoteId.str;
          if (seen.add(id)) {
            setState(() => _seenDevices = seen.length);
          }
          final name = r.advertisementData.advName.isNotEmpty
              ? r.advertisementData.advName
              : r.device.platformName;
          if (_resultIsLeaf(r)) {
            _setStatus('Found LEAF ($name / $id) · connecting…');
            if (!completer.isCompleted) completer.complete(r.device);
          }
        }
        if (seen.isNotEmpty && !completer.isCompleted) {
          _setStatus('Scanning… saw $_seenDevices device(s), waiting for LEAF');
        }
      }, onError: (e) {
        _setStatus('Scan error: $e');
      });

      _setStatus('Scanning for LEAF (15s)…');
      await FlutterBluePlus.startScan(
        timeout: const Duration(seconds: 15),
        androidUsesFineLocation: true,
      );

      BluetoothDevice? found;
      try {
        found = await completer.future.timeout(const Duration(seconds: 15));
      } on TimeoutException {
        found = null;
      }

      await FlutterBluePlus.stopScan();
      await _scanSub?.cancel();
      _scanSub = null;

      if (found == null) {
        setState(() {
          _busy = false;
          _scanning = false;
          _status =
              'LEAF not found (saw $_seenDevices BLE device(s)). WROOM serial must show BLE NUS advertising + BLE=0. Force-stop nRF Connect and retry.';
        });
        return;
      }

      setState(() {
        _scanning = false;
        _connecting = true;
        _status =
            'Connecting to ${found!.platformName.isEmpty ? "LEAF" : found.platformName}…';
      });

      _device = found;
      try {
        if (found.isConnected) {
          await found.disconnect();
          await Future<void>.delayed(const Duration(milliseconds: 400));
        }
      } catch (_) {}

      await found.connect(
        license: License.nonprofit,
        autoConnect: false,
        mtu: 185,
        timeout: const Duration(seconds: 25),
      );

      _connSub?.cancel();
      _connSub = found.connectionState.listen((s) {
        if (!mounted) return;
        if (s != BluetoothConnectionState.connected && _connected) {
          setState(() {
            _connected = false;
            _busy = false;
            _status = 'Disconnected';
          });
        }
      });

      _setStatus('Discovering Nordic UART…');
      final services = await found.discoverServices();
      BluetoothCharacteristic? tx;
      BluetoothCharacteristic? rx;
      for (final s in services) {
        if (s.uuid == Guid(kNusService)) {
          for (final c in s.characteristics) {
            if (c.uuid == Guid(kNusTx)) tx = c;
            if (c.uuid == Guid(kNusRx)) rx = c;
          }
        }
      }
      if (tx == null || rx == null) {
        await found.disconnect();
        setState(() {
          _busy = false;
          _connecting = false;
          _status =
              'Connected but NUS characteristic missing (services=${services.length})';
        });
        return;
      }

      _rxChar = rx;
      await tx.setNotifyValue(true);
      _notifySub?.cancel();
      _notifySub = tx.onValueReceived.listen(_onNotify);

      setState(() {
        _busy = false;
        _connecting = false;
        _connected = true;
        _status = 'Connected · waiting for 1 Hz NUS…';
      });
    } catch (e, st) {
      debugPrint('connectLeaf failed: $e\n$st');
      try {
        await FlutterBluePlus.stopScan();
      } catch (_) {}
      setState(() {
        _busy = false;
        _scanning = false;
        _connecting = false;
        _connected = false;
        _status = 'Connect failed: $e';
      });
    }
  }

  bool _parseCellsLine(String line) {
    if (line.startsWith('CELLS ')) {
      final map = <String, String>{};
      for (final part in line.split(RegExp(r'\s+'))) {
        final i = part.indexOf('=');
        if (i <= 0) continue;
        map[part.substring(0, i)] = part.substring(i + 1);
      }
      if (!mounted) return true;
      setState(() {
        _cellMin = int.tryParse(map['min'] ?? '');
        _cellMax = int.tryParse(map['max'] ?? '');
        _cellDv = int.tryParse(map['dV'] ?? map['dv'] ?? '');
        _cellChunks = 0;
        for (var i = 0; i < _cells.length; i++) {
          _cells[i] = null;
        }
        _status = 'UDS cells header · min=$_cellMin max=$_cellMax';
      });
      return true;
    }
    final cv = RegExp(r'^CV(\d+)=(.*)$').firstMatch(line);
    if (cv != null) {
      final chunk = int.tryParse(cv.group(1) ?? '') ?? -1;
      if (chunk < 0 || chunk > 5) return true;
      final vals = cv
          .group(2)!
          .split(',')
          .map((s) => int.tryParse(s.trim()))
          .toList();
      if (!mounted) return true;
      setState(() {
        for (var i = 0; i < vals.length && i < 16; i++) {
          final idx = chunk * 16 + i;
          if (idx < _cells.length) _cells[idx] = vals[i];
        }
        _cellChunks = (_cellChunks | (1 << chunk));
        final got = _cells.whereType<int>().length;
        _status = 'UDS cells $got/96';
      });
      return true;
    }
    return false;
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
    if (_parseCellsLine(line)) return;

    final t = Telemetry.parse(line);
    final now = t.at;
    void push(List<HistPoint> h, double? v) {
      if (v == null) return;
      h.add(HistPoint(now, v));
      if (h.length > _histCap) h.removeRange(0, h.length - _histCap);
    }

    push(_socHist, t.soc);
    push(_spdHist, t.speed);
    push(_aHist, t.packA);
    _onRaceSpeed(t.speed, now);
    if (!mounted) return;
    setState(() {
      _tel = t;
      if (_racePhase == RacePhase.idle || _racePhase == RacePhase.done) {
        _status = 'Live · ${now.hour.toString().padLeft(2, '0')}:'
            '${now.minute.toString().padLeft(2, '0')}:'
            '${now.second.toString().padLeft(2, '0')}';
      }
    });
  }

  String _raceKindLabel(RaceKind k) =>
      k == RaceKind.zero100 ? '0–100' : '80–120';

  double _raceStopGate(RaceKind k) =>
      k == RaceKind.zero100 ? 100.0 : 120.0;

  void _clearRaceTimers() {
    _raceUiTick?.cancel();
    _raceUiTick = null;
    _raceTimeout?.cancel();
    _raceTimeout = null;
  }

  Future<void> _setSpdFast(bool on) async {
    await _sendCmd(on ? 'SPDFAST ON' : 'SPDFAST OFF');
  }

  Future<void> _armRace(RaceKind kind) async {
    if (!_connected) {
      _setStatus('Connect LEAF before arming race timer');
      return;
    }
    if (_racePhase == RacePhase.armed || _racePhase == RacePhase.running) {
      if (_raceKind == kind) {
        await _abortRace('Canceled');
        return;
      }
      await _abortRace('Switched');
    }

    _clearRaceTimers();
    final spd = _tel.speed;
    final below = kind == RaceKind.zero100
        ? (spd == null || spd <= _kZeroGate)
        : (spd == null || spd < 80.0);

    setState(() {
      _raceKind = kind;
      _racePhase = RacePhase.armed;
      _raceStartAt = null;
      _raceElapsed = null;
      _raceSawBelowGate = below;
      _status = below
          ? '${_raceKindLabel(kind)} armed · waiting for start…'
          : '${_raceKindLabel(kind)} armed · slow below '
              '${kind == RaceKind.zero100 ? "2" : "80"} km/h first';
    });

    await _setSpdFast(true);
    _raceTimeout = Timer(_kRaceTimeout, () {
      if (!mounted) return;
      if (_racePhase == RacePhase.armed || _racePhase == RacePhase.running) {
        _abortRace('Timeout (${_kRaceTimeout.inSeconds}s)');
      }
    });
  }

  Future<void> _abortRace(String why) async {
    _clearRaceTimers();
    final kind = _raceKind;
    setState(() {
      _racePhase = RacePhase.aborted;
      _raceElapsed = null;
      _raceStartAt = null;
      _status = '${_raceKindLabel(kind)} $why';
      _raceKind = RaceKind.none;
    });
    await _setSpdFast(false);
  }

  void _finishRace(DateTime at) {
    final start = _raceStartAt;
    final kind = _raceKind;
    if (start == null || kind == RaceKind.none) return;
    final sec = at.difference(start).inMilliseconds / 1000.0;
    _clearRaceTimers();
    setState(() {
      _raceElapsed = sec;
      _racePhase = RacePhase.done;
      _lastRace = RaceResult(kind, sec, at);
      _status =
          '${_raceKindLabel(kind)} = ${sec.toStringAsFixed(1)} s';
      _raceKind = RaceKind.none;
    });
    _setSpdFast(false);
  }

  void _onRaceSpeed(double? spd, DateTime at) {
    if (spd == null) return;
    if (_racePhase != RacePhase.armed && _racePhase != RacePhase.running) {
      return;
    }
    final kind = _raceKind;
    if (kind == RaceKind.none) return;

    if (_racePhase == RacePhase.armed) {
      if (kind == RaceKind.zero100) {
        if (spd <= _kZeroGate) {
          _raceSawBelowGate = true;
          if (mounted) {
            setState(() =>
                _status = '0–100 armed · stationary · go when ready');
          }
        } else if (_raceSawBelowGate && spd > _kMoveGate) {
          _raceStartAt = at;
          _racePhase = RacePhase.running;
          _raceElapsed = 0;
          _raceUiTick?.cancel();
          _raceUiTick = Timer.periodic(const Duration(milliseconds: 100), (_) {
            final s = _raceStartAt;
            if (!mounted || s == null || _racePhase != RacePhase.running) {
              return;
            }
            setState(() {
              _raceElapsed =
                  DateTime.now().difference(s).inMilliseconds / 1000.0;
              _status =
                  '0–100 running · ${_raceElapsed!.toStringAsFixed(1)} s · '
                  '${_fmt(_tel.speed, 1)} km/h';
            });
          });
          if (mounted) {
            setState(() => _status = '0–100 started!');
          }
        }
      } else {
        // 80→120: must see below 80, then cross ≥80 to start
        if (spd < 80.0) {
          _raceSawBelowGate = true;
          if (mounted) {
            setState(() =>
                _status = '80–120 armed · below 80 · accelerate through');
          }
        } else if (_raceSawBelowGate && spd >= 80.0) {
          _raceStartAt = at;
          _racePhase = RacePhase.running;
          _raceElapsed = 0;
          _raceUiTick?.cancel();
          _raceUiTick = Timer.periodic(const Duration(milliseconds: 100), (_) {
            final s = _raceStartAt;
            if (!mounted || s == null || _racePhase != RacePhase.running) {
              return;
            }
            setState(() {
              _raceElapsed =
                  DateTime.now().difference(s).inMilliseconds / 1000.0;
              _status =
                  '80–120 running · ${_raceElapsed!.toStringAsFixed(1)} s · '
                  '${_fmt(_tel.speed, 1)} km/h';
            });
          });
          if (mounted) {
            setState(() => _status = '80–120 started @ ${_fmt(spd, 1)}!');
          }
        }
      }
    }

    if (_racePhase == RacePhase.running) {
      final stop = _raceStopGate(kind);
      if (spd >= stop) {
        _finishRace(at);
      }
    }
  }

  Future<void> disconnect() async {
    await _notifySub?.cancel();
    _notifySub = null;
    await _connSub?.cancel();
    _connSub = null;
    await _scanSub?.cancel();
    _scanSub = null;
    try {
      await FlutterBluePlus.stopScan();
    } catch (_) {}
    try {
      await _device?.disconnect();
    } catch (_) {}
    _clearRaceTimers();
    if (!mounted) return;
    setState(() {
      _device = null;
      _rxChar = null;
      _busy = false;
      _scanning = false;
      _connecting = false;
      _connected = false;
      _raceKind = RaceKind.none;
      _racePhase = RacePhase.idle;
      _raceElapsed = null;
      _raceStartAt = null;
      _status = 'Disconnected — tap Connect LEAF';
    });
  }

  String _fmt(double? v, int d, [String u = '']) {
    if (v == null) return '—';
    return '${v.toStringAsFixed(d)}$u';
  }

  @override
  Widget build(BuildContext context) {
    final busy = _busy || _scanning || _connecting;
    final btnLabel = _connected
        ? 'Disconnect'
        : (busy ? 'Cancel' : 'Connect LEAF');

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
              Text(
                'ZE1 OBD · BLE NUS · v$kAppVersion',
                textAlign: TextAlign.center,
                style: const TextStyle(color: kMuted, fontSize: 14),
              ),
              const SizedBox(height: 12),
              Center(
                child: FilledButton(
                  onPressed: onConnectPressed,
                  style: FilledButton.styleFrom(
                    backgroundColor: _connected || busy
                        ? kWait
                        : const Color(0xFF1E2E20),
                    foregroundColor: kInk,
                    side: const BorderSide(color: Color(0xFF3A5A3A)),
                    padding: const EdgeInsets.symmetric(
                        horizontal: 22, vertical: 12),
                  ),
                  child: Text(btnLabel),
                ),
              ),
              if (_needSettings) ...[
                const SizedBox(height: 10),
                Center(
                  child: OutlinedButton(
                    onPressed: () async {
                      await openAppSettings();
                      _setStatus(
                          'After enabling Nearby devices / Bluetooth, return and tap Connect LEAF');
                    },
                    style: OutlinedButton.styleFrom(
                      foregroundColor: kSoc,
                      side: const BorderSide(color: Color(0xFF3A5A3A)),
                    ),
                    child: const Text('Open app settings (uprawnienia)'),
                  ),
                ),
              ],
              const SizedBox(height: 8),
              Text(
                _status,
                textAlign: TextAlign.center,
                style: TextStyle(
                  color: _needSettings ? kWait : kMuted,
                  fontSize: 13,
                  fontWeight:
                      _needSettings ? FontWeight.w600 : FontWeight.w400,
                ),
              ),
              const SizedBox(height: 16),

              // Hero metrics: SOC / SOH / Hx / Speed
              Row(
                children: [
                  Expanded(
                    child: _metricCard('SOC', _fmt(_tel.soc, 1, '%'), kSoc,
                        big: true),
                  ),
                  const SizedBox(width: 10),
                  Expanded(
                    child: _metricCard('SOH', _fmt(_tel.soh, 0, '%'), kSoh,
                        big: true),
                  ),
                ],
              ),
              const SizedBox(height: 10),
              Row(
                children: [
                  Expanded(
                    child: _metricCard('Hx', _fmt(_tel.hx, 1), kHx, big: true),
                  ),
                  const SizedBox(width: 10),
                  Expanded(
                    child: _metricCard(
                        'Speed', _fmt(_tel.speed, 1, ' km/h'), kSpd,
                        big: true),
                  ),
                ],
              ),
              const SizedBox(height: 12),

              _raceCard(),
              const SizedBox(height: 12),

              // Secondary: Ah / temps / pack
              Row(
                children: [
                  Expanded(
                    child: _metricCard('Ah CAC', _fmt(_tel.ah, 2), kInk),
                  ),
                  const SizedBox(width: 8),
                  Expanded(
                    child: _metricCard('Ah rem', _fmt(_tel.ahr, 2), kInk),
                  ),
                  const SizedBox(width: 8),
                  Expanded(
                    child: _metricCard(
                      'Temp',
                      _tel.tAvg != null
                          ? '${_fmt(_tel.tMin, 0)}–${_fmt(_tel.tMax, 0)}°'
                          : '—',
                      kInk,
                    ),
                  ),
                ],
              ),
              const SizedBox(height: 10),
              Row(
                children: [
                  Expanded(
                    child:
                        _metricCard('Pack V', _fmt(_tel.packV, 1, ' V'), kInk),
                  ),
                  const SizedBox(width: 8),
                  Expanded(
                    child:
                        _metricCard('Pack A', _fmt(_tel.packA, 1, ' A'), kAmp),
                  ),
                  const SizedBox(width: 8),
                  Expanded(
                    child: _metricCard(
                        'Pack kW', _fmt(_tel.packKw, 1, ' kW'), kInk),
                  ),
                ],
              ),
              const SizedBox(height: 12),

              _card(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Row(
                      children: [
                        const Text('Field controls',
                            style: TextStyle(
                                fontWeight: FontWeight.w700, fontSize: 15)),
                        const Spacer(),
                        _badge(
                          '500k / ${_canMode.toUpperCase()}',
                          ok: _connected,
                        ),
                      ],
                    ),
                    const SizedBox(height: 8),
                    const Text(
                      'Car bus is 500 kbps. LISTEN = sniff · NORMAL = OBD/UDS TX.',
                      style: TextStyle(color: kMuted, fontSize: 12),
                    ),
                    const SizedBox(height: 10),
                    Wrap(
                      spacing: 8,
                      runSpacing: 8,
                      children: [
                        _cmdButton('500k LISTEN', () async {
                          setState(() => _canMode = 'listen');
                          await _sendCmd('CAN 500 LISTEN',
                              status: 'Sent: 500k LISTEN');
                        }),
                        _cmdButton('500k NORMAL', () async {
                          setState(() => _canMode = 'normal');
                          await _sendCmd('CAN 500 NORMAL',
                              status: 'Sent: 500k NORMAL');
                        }),
                        _cmdButton('Reset RX', () async {
                          await _sendCmd('RESET',
                              status: 'Sent: RESET counters');
                        }),
                        _cmdButton('UDS cell poll', () async {
                          setState(() => _canMode = 'normal');
                          await _sendCmd('UDS',
                              status: 'Sent: UDS cell poll (21 02)');
                        }),
                        _cmdButton('OBD poll', () async {
                          setState(() => _canMode = 'normal');
                          await _sendCmd('OBD',
                              status:
                                  'Sent: OBD ZE1 (SOC/Hx/Ah/temps/speed/SOH)');
                        }),
                        _cmdButton('OBD off', () async {
                          await _sendCmd('OBD OFF', status: 'Sent: OBD OFF');
                        }),
                      ],
                    ),
                    const SizedBox(height: 6),
                    const Text(
                      'Silent OBD: firmware auto-starts OBD after ~3s RX=0 (→ NORMAL @500k).',
                      style: TextStyle(color: kMuted, fontSize: 11),
                    ),
                  ],
                ),
              ),
              const SizedBox(height: 12),
              _card(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Row(
                      children: [
                        const Text('Link',
                            style: TextStyle(
                                fontWeight: FontWeight.w700, fontSize: 15)),
                        const Spacer(),
                        _badge(
                          _connected ? 'RX ${_tel.rx ?? 0}' : 'offline',
                          ok: _connected && (_tel.rx ?? 0) > 0,
                        ),
                      ],
                    ),
                    const SizedBox(height: 6),
                    _kv('RX total', '${_tel.rx ?? '—'}'),
                    _kv(
                      'Recent IDs',
                      _tel.ids.isEmpty ? '—' : _tel.ids.join(' '),
                    ),
                  ],
                ),
              ),
              const SizedBox(height: 12),
              _cellBarsCard(),
              const SizedBox(height: 12),
              _chartCard('SOC history', _socHist, kSoc, 0, 100, '%'),
              const SizedBox(height: 12),
              _chartCard('Speed (km/h)', _spdHist, kSpd, 0, 140, ''),
              const SizedBox(height: 12),
              _chartCard('Pack current (A)', _aHist, kAmp, -200, 200, 'A'),
              const SizedBox(height: 18),
              const Text(
                'NUS: SOC SOH HX AH AHR SPD TMIN TMAX TAVG V A KW RX IDS',
                textAlign: TextAlign.center,
                style: TextStyle(color: kMuted, fontSize: 11),
              ),
            ],
          ),
        ),
      ),
    );
  }

  Widget _raceCard() {
    final active = _racePhase == RacePhase.armed ||
        _racePhase == RacePhase.running;
    final elapsed = _raceElapsed;
    final last = _lastRace;
    String phaseText;
    switch (_racePhase) {
      case RacePhase.armed:
        phaseText = 'ARMED ${_raceKindLabel(_raceKind)}';
        break;
      case RacePhase.running:
        phaseText = 'RUNNING ${_raceKindLabel(_raceKind)}';
        break;
      case RacePhase.done:
        phaseText = last != null
            ? 'LAST ${last.label} ${last.seconds.toStringAsFixed(1)} s'
            : 'DONE';
        break;
      case RacePhase.aborted:
        phaseText = 'CANCELED';
        break;
      case RacePhase.idle:
        phaseText = last != null
            ? 'LAST ${last.label} ${last.seconds.toStringAsFixed(1)} s'
            : 'IDLE';
        break;
    }
    return _card(
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Row(
            children: [
              const Text('Race timer',
                  style:
                      TextStyle(fontWeight: FontWeight.w700, fontSize: 15)),
              const Spacer(),
              _badge(phaseText, ok: _racePhase == RacePhase.done || !active),
            ],
          ),
          const SizedBox(height: 6),
          Text(
            active && elapsed != null
                ? '${elapsed.toStringAsFixed(1)} s'
                : (last != null
                    ? '${last.label}: ${last.seconds.toStringAsFixed(1)} s'
                    : 'Arm · start on SPD gate · stop at target'),
            style: TextStyle(
              color: active ? kSpd : kMuted,
              fontSize: active ? 36 : 13,
              fontWeight: active ? FontWeight.w700 : FontWeight.w400,
              height: 1.1,
            ),
          ),
          const SizedBox(height: 10),
          Wrap(
            spacing: 8,
            runSpacing: 8,
            children: [
              _raceButton(
                '0–100',
                RaceKind.zero100,
                active && _raceKind == RaceKind.zero100,
              ),
              _raceButton(
                '80–120',
                RaceKind.eighty120,
                active && _raceKind == RaceKind.eighty120,
              ),
              if (active)
                OutlinedButton(
                  onPressed: () => _abortRace('Canceled'),
                  style: OutlinedButton.styleFrom(
                    foregroundColor: kWait,
                    side: const BorderSide(color: kWait),
                    padding: const EdgeInsets.symmetric(
                        horizontal: 12, vertical: 10),
                  ),
                  child: const Text('Cancel'),
                ),
            ],
          ),
          const SizedBox(height: 6),
          const Text(
            '0–100: arm while ≤2 km/h, starts when moving, stops ≥100. '
            '80–120: arm below 80, starts crossing 80, stops ≥120. '
            'Uses SPDFAST (~5 Hz) while armed.',
            style: TextStyle(color: kMuted, fontSize: 11),
          ),
        ],
      ),
    );
  }

  Widget _raceButton(String label, RaceKind kind, bool isActive) {
    return OutlinedButton(
      onPressed: _connected ? () => _armRace(kind) : null,
      style: OutlinedButton.styleFrom(
        foregroundColor: isActive ? kBg : kInk,
        backgroundColor: isActive ? kSpd : Colors.transparent,
        side: BorderSide(color: isActive ? kSpd : const Color(0xFF3A5A3A)),
        padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 10),
      ),
      child: Text(isActive ? 'Stop $label' : label),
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
      padding: const EdgeInsets.symmetric(vertical: 4),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Expanded(
              child:
                  Text(k, style: const TextStyle(color: kMuted, fontSize: 13))),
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

  Widget _cmdButton(String label, Future<void> Function() onTap) {
    return OutlinedButton(
      onPressed: _connected
          ? () {
              onTap();
            }
          : null,
      style: OutlinedButton.styleFrom(
        foregroundColor: kInk,
        side: const BorderSide(color: Color(0xFF3A5A3A)),
        padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 10),
      ),
      child: Text(label),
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
              fontSize: big ? 32 : 20,
              fontWeight: FontWeight.w700,
              height: 1.05,
            ),
          ),
        ],
      ),
    );
  }

  Widget _cellBarsCard() {
    final vals = _cells.whereType<int>().toList();
    final has = vals.length >= 16;
    final minV = (_cellMin ?? (has ? vals.reduce(math.min) : 3800)).toDouble();
    final maxV = (_cellMax ?? (has ? vals.reduce(math.max) : 4200)).toDouble();
    final span = math.max(20.0, maxV - minV);
    final yMin = minV - span * 0.15;
    final yMax = maxV + span * 0.15;
    return _card(
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Row(
            children: [
              const Expanded(
                child: Text('Cell voltages (UDS 21 02)',
                    style:
                        TextStyle(fontWeight: FontWeight.w700, fontSize: 15)),
              ),
              Text(
                has
                    ? '${vals.length}/96 · Δ${_cellDv ?? (maxV - minV).round()} mV'
                    : 'Tap UDS cell poll',
                style: const TextStyle(color: kMuted, fontSize: 11),
              ),
            ],
          ),
          if (has) ...[
            const SizedBox(height: 6),
            Row(
              children: [
                _legendDot(kCellLo, 'low'),
                const SizedBox(width: 10),
                _legendDot(kCellMid, 'mid'),
                const SizedBox(width: 10),
                _legendDot(kCellHi, 'high'),
                const Spacer(),
                Text(
                  'rel. ${_cellMin ?? minV.round()}–${_cellMax ?? maxV.round()} mV',
                  style: const TextStyle(color: kMuted, fontSize: 11),
                ),
              ],
            ),
          ],
          const SizedBox(height: 8),
          SizedBox(
            height: 168,
            child: !has
                ? const Center(
                    child: Text('Waiting for CELLS / CV0…CV5 over BLE…',
                        style: TextStyle(color: kMuted)),
                  )
                : BarChart(
                    BarChartData(
                      minY: yMin,
                      maxY: yMax,
                      alignment: BarChartAlignment.spaceBetween,
                      gridData: FlGridData(
                        show: true,
                        drawVerticalLine: false,
                        horizontalInterval: math.max(5, span / 4),
                        getDrawingHorizontalLine: (v) => const FlLine(
                          color: Color(0xFF243024),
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
                            reservedSize: 40,
                            getTitlesWidget: (v, m) => Text(
                              v.toStringAsFixed(0),
                              style: const TextStyle(
                                  color: Color(0xFF6F7F6C), fontSize: 9),
                            ),
                          ),
                        ),
                      ),
                      borderData: FlBorderData(show: false),
                      barGroups: [
                        for (var i = 0; i < 96; i++)
                          BarChartGroupData(
                            x: i,
                            barRods: [
                              BarChartRodData(
                                toY: (_cells[i] ?? minV)
                                    .toDouble()
                                    .clamp(yMin, yMax),
                                width: 2.2,
                                borderRadius: BorderRadius.zero,
                                color: () {
                                  final v = _cells[i];
                                  if (v == null) return kLine;
                                  final t = span > 0
                                      ? ((v - minV) / span).clamp(0.0, 1.0)
                                      : 0.5;
                                  if (t <= 0.15) return kCellLo;
                                  if (t >= 0.85) return kCellHi;
                                  return kCellMid;
                                }(),
                              ),
                            ],
                          ),
                      ],
                    ),
                  ),
          ),
        ],
      ),
    );
  }

  Widget _legendDot(Color c, String label) {
    return Row(
      mainAxisSize: MainAxisSize.min,
      children: [
        Container(
          width: 8,
          height: 8,
          decoration: BoxDecoration(color: c, shape: BoxShape.circle),
        ),
        const SizedBox(width: 4),
        Text(label, style: const TextStyle(color: kMuted, fontSize: 11)),
      ],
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
              style:
                  const TextStyle(fontWeight: FontWeight.w700, fontSize: 15)),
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
                        getDrawingHorizontalLine: (v) => const FlLine(
                          color: Color(0xFF243024),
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
