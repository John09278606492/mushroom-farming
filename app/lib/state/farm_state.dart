import 'dart:async';

import 'package:flutter/foundation.dart';

import '../data/farm_repository.dart';
import '../logic/alerts.dart';
import '../logic/notices.dart';
import '../ml/harvest_classifier.dart';
import '../ml/harvest_input.dart' show harvestModelVersion;
import '../models/farm_models.dart';

/// A command the app sent that the controller has not confirmed yet.
class _Pending<T> {
  _Pending(this.want, this.sentAt);
  final T want;
  final DateTime sentAt;
}

/// Holds the latest farm data for the whole UI and sends commands.
///
/// It listens to every repository stream once and rebuilds listeners every
/// second so "updated 5 s ago" and the online/offline state stay current.
class FarmState extends ChangeNotifier {
  FarmState(this.repo,
      {DateTime Function()? clock, bool tickEverySecond = true, this.classifier})
      : _clock = clock ?? DateTime.now {
    _subs.addAll([
      repo.watchLive().listen(_onLive),
      repo.watchControl().listen((v) => _set(() => control = v)),
      repo.watchSetpoints().listen((v) => _set(() {
            setpoints = v;
            setpointsLoaded = true;
          })),
      repo.watchSchedules().listen((v) => _set(() => schedules = v)),
      repo.watchCamera().listen((v) {
        _set(() => camera = v);
        _checkPhoto();
      }),
      repo.watchHarvest().listen(_onHarvest),
      repo.watchBatches().listen((v) => _set(() => batches = v)),
      repo.watchConnection().listen((v) => _set(() {
            phoneConnected = v;
            _checkAlerts();
          })),
    ]);
    if (tickEverySecond) {
      _ticker = Timer.periodic(const Duration(seconds: 1), (_) => _onTick());
    }
  }

  /// A command not confirmed within this time is reported as failed.
  static const commandTimeout = Duration(seconds: 20);

  final FarmRepository repo;

  /// Runs the harvest model on new photos; null where it cannot run (web).
  final HarvestClassifier? classifier;
  final DateTime Function() _clock;
  final _subs = <StreamSubscription<Object?>>[];
  Timer? _ticker;
  bool _disposed = false;

  LiveData live = LiveData.empty;
  bool liveLoaded = false;
  ControlState control = ControlState.empty;
  Setpoints setpoints = Setpoints.fruiting;
  bool setpointsLoaded = false;
  ScheduleTable schedules = emptyScheduleTable();
  CameraShot? camera;
  HarvestResult? harvest;
  bool harvestLoaded = false;

  /// True while this phone runs the model on a photo.
  bool harvestChecking = false;

  /// Why the last photo could not be checked, if it failed.
  String? harvestCheckError;
  DateTime? _triedPhoto;
  DateTime? _announcedHarvest;
  List<Batch> batches = const [];
  bool phoneConnected = true;

  final Map<DeviceId, _Pending<bool>> _pendingDevices = {};
  _Pending<FarmMode>? _pendingMode;

  /// One-shot messages for the UI (shown as snack bars), e.g. timeouts.
  final _messages = StreamController<String>.broadcast();
  Stream<String> get messages => _messages.stream;

  DateTime get now => _clock();
  bool get online => live.isOnline(now);

  List<FarmAlert> get alerts {
    if (!phoneConnected) {
      // Without internet every reading looks old, so "controller offline"
      // would blame the farm for the phone's problem.
      return [
        phoneOfflineAlert,
        if (liveLoaded)
          ...computeAlerts(live, setpoints, now).where((a) => a.title != 'Controller offline'),
      ];
    }
    return liveLoaded ? computeAlerts(live, setpoints, now) : const [];
  }

  static const phoneOfflineAlert = FarmAlert(Severity.critical, 'Phone has no internet',
      'The app cannot reach the farm. The farm keeps running on its own.');

  // ---- Notifications -------------------------------------------------------

  final _tracker = AlertTracker();
  final _notices = StreamController<Notice>.broadcast();

  /// Fires when a problem starts or a serious one clears.
  Stream<Notice> get notices => _notices.stream;

  /// Newest first, kept for this session (the bell on the home screen).
  final List<Notice> inbox = [];
  int unread = 0;

  void markInboxRead() => _set(() => unread = 0);

  void clearInbox() => _set(() {
        inbox.clear();
        unread = 0;
      });

  void _checkAlerts() {
    // Wait for the real targets too, or the defaults could raise false alarms.
    if (phoneConnected && (!liveLoaded || !setpointsLoaded)) return;
    _tracker.update(alerts, now).forEach(_announce);
  }

  void _announce(Notice n) {
    if (_disposed) return;
    inbox.insert(0, n);
    if (inbox.length > 100) inbox.removeLast();
    unread++;
    _notices.add(n);
  }

  // ---- Harvest check -------------------------------------------------------

  /// Results older than this are not announced (e.g. when the app opens).
  static const harvestNoticeMaxAge = Duration(hours: 3);

  void _onHarvest(HarvestResult? v) {
    _set(() {
      harvest = v;
      harvestLoaded = true;
    });
    if (v != null && v.ts != _announcedHarvest && now.difference(v.ts) < harvestNoticeMaxAge) {
      _announcedHarvest = v.ts;
      final n = harvestNotice(v, now);
      if (n != null) _announce(n);
    }
    _checkPhoto();
  }

  /// Runs the model on the latest photo once, unless it already has a result.
  Future<void> _checkPhoto() async {
    final c = classifier;
    final shot = camera;
    if (c == null || shot == null || !harvestLoaded || harvestChecking || _disposed) return;
    final done = harvest;
    if (done != null && !done.ts.isBefore(shot.ts)) return;
    if (_triedPhoto == shot.ts) return; // failed once; wait for the next photo
    _triedPhoto = shot.ts;
    _set(() {
      harvestChecking = true;
      harvestCheckError = null;
    });
    try {
      final p = await c.classify(shot.jpeg);
      if (_disposed) return;
      if (p == null) {
        _set(() => harvestCheckError = 'The photo could not be read.');
        return;
      }
      await repo.saveHarvest(HarvestResult(
        ts: shot.ts,
        label: p.label,
        confidence: p.confidence,
        streak: nextStreak(done, p),
        model: harvestModelVersion,
      ));
    } catch (e) {
      _set(() => harvestCheckError = 'Harvest check failed: $e');
    } finally {
      _set(() => harvestChecking = false);
    }
    _checkPhoto(); // a newer photo may have arrived meanwhile
  }

  Batch? get openBatch {
    for (final b in batches) {
      if (b.isOpen) return b;
    }
    return null;
  }

  bool isDevicePending(DeviceId d) => _pendingDevices.containsKey(d);

  /// The state to show on a switch: the requested one while pending.
  bool deviceDisplayState(DeviceId d) => _pendingDevices[d]?.want ?? live.deviceOn(d);

  bool get modePending => _pendingMode != null;
  FarmMode get modeDisplay => _pendingMode?.want ?? live.mode;

  String? lockReason(DeviceId d) => deviceLockReason(d, live, now);

  void _set(VoidCallback f) {
    if (_disposed) return;
    f();
    notifyListeners();
  }

  void _onLive(LiveData v) {
    _set(() {
      live = v;
      liveLoaded = true;
      _pendingDevices.removeWhere((d, p) => v.deviceOn(d) == p.want);
      if (_pendingMode != null && v.mode == _pendingMode!.want) _pendingMode = null;
      _checkAlerts();
    });
  }

  void _onTick() {
    final t = now;
    final timedOut = _pendingDevices.entries
        .where((e) => t.difference(e.value.sentAt) > commandTimeout)
        .map((e) => e.key)
        .toList();
    for (final d in timedOut) {
      _pendingDevices.remove(d);
      _messages.add('${d.label}: the controller did not respond.');
    }
    if (_pendingMode != null && t.difference(_pendingMode!.sentAt) > commandTimeout) {
      _pendingMode = null;
      _messages.add('Mode change: the controller did not respond.');
    }
    _set(_checkAlerts);
  }

  /// Returns an error message, or null when the command was sent.
  Future<String?> setDevice(DeviceId d, bool on) async {
    final reason = lockReason(d);
    if (reason != null) return reason;
    _set(() => _pendingDevices[d] = _Pending(on, now));
    try {
      await repo.setDevice(d, on);
      return null;
    } catch (e) {
      _set(() => _pendingDevices.remove(d));
      return 'Could not send the command: $e';
    }
  }

  Future<String?> setMode(FarmMode mode) async {
    if (!online) return 'Controller offline';
    _set(() => _pendingMode = _Pending(mode, now));
    try {
      await repo.setMode(mode);
      return null;
    } catch (e) {
      _set(() => _pendingMode = null);
      return 'Could not change the mode: $e';
    }
  }

  Future<String?> saveSetpoints(Setpoints sp) => _guard(() => repo.saveSetpoints(sp));

  Future<String?> saveSchedule(ScheduleDevice d, int slot, Schedule? s) =>
      _guard(() => repo.saveSchedule(d, slot, s));

  Future<String?> startBatch() => _guard(repo.startBatch);

  Future<String?> finishBatch(String id, {double? weightG, String notes = ''}) =>
      _guard(() => repo.finishBatch(id, weightG: weightG, notes: notes));

  Future<String?> _guard(Future<void> Function() action) async {
    try {
      await action();
      return null;
    } on ArgumentError catch (e) {
      return e.message?.toString() ?? e.toString();
    } catch (e) {
      return 'Could not save: $e';
    }
  }

  @override
  void dispose() {
    _disposed = true;
    classifier?.dispose();
    _ticker?.cancel();
    for (final s in _subs) {
      s.cancel();
    }
    _messages.close();
    _notices.close();
    super.dispose();
  }
}
