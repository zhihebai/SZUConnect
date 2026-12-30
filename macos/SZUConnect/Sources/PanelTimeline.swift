#if os(macOS)
import Foundation

enum PanelTime {
    static func clock(_ date: Date, seconds: Bool = false) -> String {
        let c = Calendar.current.dateComponents([.hour, .minute, .second], from: date)
        let hm = String(format: "%02d:%02d", c.hour ?? 0, c.minute ?? 0)
        return seconds ? hm + String(format: ":%02d", c.second ?? 0) : hm
    }
    static func ago(_ date: Date, now: Date) -> String {
        let minutes = Int(max(0, now.timeIntervalSince(date)) / 60)
        if minutes < 1 { return SharedCopy.t("workspace.panel.justNow") }
        if minutes < 60 { return SharedCopy.f("workspace.panel.minutesAgo", ["count": String(minutes)]) }
        return (Calendar.current.isDate(date, inSameDayAs: now) ? "" : day(date, now: now) + " ") + clock(date) + " "
    }
    static func day(_ date: Date, now: Date) -> String {
        let calendar = Calendar.current
        if calendar.isDate(date, inSameDayAs: now) { return SharedCopy.t("workspace.panel.today") }
        if let yesterday = calendar.date(byAdding: .day, value: -1, to: now), calendar.isDate(date, inSameDayAs: yesterday) {
            return SharedCopy.t("workspace.panel.yesterday")
        }
        return date.formatted(date: .abbreviated, time: .omitted)
    }
}

extension ConnectionSample {
    var wasInterrupted: Bool {
        completeResult == "cancelled" || appleState == "cancelled" || microsoftState == "cancelled"
    }
    var panelTitle: String {
        if wasInterrupted { return SharedCopy.t("status.cancelled.headline") }
        if isHistoricalFailure && online { return SharedCopy.t("workspace.panel.partial") }
        if online { return SharedCopy.t("workspace.panel.online") }
        if diagnosis == .portal { return SharedCopy.t("workspace.panel.portal") }
        if diagnosis == .timeout { return SharedCopy.t("workspace.panel.unanswered") }
        return diagnosis.title
    }
    var appleValue: String { Self.endpoint(appleState, appleMilliseconds) }
    var microsoftValue: String { Self.endpoint(microsoftState, microsoftMilliseconds) }

    private static func endpoint(_ state: String, _ milliseconds: Double?) -> String {
        if state == "success", let value = milliseconds.flatMap(ConnectivityEndpointResult.displayMilliseconds) {
            return "\(value) ms"
        }
        return ConnectivityEndpointState(rawValue: state)?.title ?? SharedCopy.t("workspace.unknownValue")
    }

    var panelDetails: String {
        let scope = isBaseOnlyConfirmation ? resultTitle : probeMode.flatMap(ConnectivityProbeMode.init(rawValue:))?.title
        var pieces = [scope, interface.isEmpty ? nil : NetworkNaming.display(interface)].compactMap { $0 }
        if let count = websiteTotal, count > 0, let passed = websitePassed { pieces.append(SharedCopy.f("workspace.panel.score", ["passed": String(passed), "total": String(count)])) }
        return pieces.joined(separator: "，")
    }
}

/// Time is compressed only between observations. A cancelled probe neither opens
/// an incident nor proves recovery. No sample is inferred during a sleep gap.
struct PanelTimeline: Equatable {
    struct Gap: Equatable, Identifiable {
        let id: UUID
        let first: CGFloat
        var last: CGFloat
        var samples: [ConnectionSample]
        var recovery: ConnectionSample?
        var start: Date { samples[0].date }
        var title: String {
            if samples.contains(where: { $0.diagnosis == .portal }) { return SharedCopy.t("workspace.panel.portal") }
            if let failed = samples.first(where: { !$0.online }) { return failed.panelTitle }
            if let s = samples.first {
                if s.appleState == "timeout" { return SharedCopy.t("workspace.panel.appleFailure") }
                if s.microsoftState == "timeout" { return SharedCopy.t("workspace.panel.microsoftFailure") }
                if s.appleState == "success" && s.microsoftState == "success" { return SharedCopy.t("workspace.panel.websiteFailure") }
                return s.panelTitle
            }
            return ""
        }
        func story(_ events: [ConnectionEvent]) -> [(Date, String)] {
            guard let end = recovery?.date ?? samples.last?.date else { return [] }
            var rows = [(Date, String)]()
            var previous = ""
            var count = 0
            for s in samples {
                let value = "Apple " + s.appleValue + "，Microsoft " + s.microsoftValue
                if previous == value, count > 0 {
                    count += 1
                    rows[rows.count - 1].1 = value + SharedCopy.f("workspace.panel.total", ["count": String(count)])
                } else {
                    rows.append((s.date, value))
                    previous = value
                    count = 1
                }
            }
            for e in events where e.date >= start && e.date.timeIntervalSince(end) <= 1 { rows.append((e.date, e.displayMessage)) }
            if let s = recovery { rows.append((s.date, SharedCopy.t("workspace.panel.passed"))) }
            return rows.sorted { $0.0 < $1.0 }
        }
    }
    struct Point: Equatable {
        let sample: ConnectionSample
        let fraction: CGFloat
    }
    let points: [Point]
    let gaps: [Gap]

    init(_ samples: [ConnectionSample] = [], now: Date = Date()) {
        let recent = samples.filter { (0..<86400).contains(now.timeIntervalSince($0.date)) }
        var elapsed: [TimeInterval] = []
        var total: TimeInterval = 0
        for (index, item) in recent.enumerated() {
            if index > 0 { total += min(720, max(0, item.date.timeIntervalSince(recent[index - 1].date))) }
            elapsed.append(total)
        }
        points = zip(recent, elapsed).map { Point(sample: $0.0, fraction: $0.1 / max(1, total)) }
        var series: [Gap] = []
        var active: Int?
        for point in points {
            let s = point.sample
            if s.wasInterrupted { continue }
            if s.isHistoricalFailure {
                if let index = active, let last = series[index].samples.last, s.date.timeIntervalSince(last.date) < 600 {
                    series[index].samples.append(s)
                    series[index].last = point.fraction
                } else {
                    active = series.count
                    series.append(Gap(id: s.id, first: point.fraction, last: point.fraction, samples: [s]))
                }
            } else if s.online, let index = active {
                series[index].recovery = s
                active = nil
            }
        }
        gaps = series
    }

    func nearest(to x: CGFloat, width: CGFloat) -> Point? {
        guard !points.isEmpty else { return nil }
        let f = (x - 6) / max(1, width - 40)
        var lo = 0, hi = points.count
        while lo < hi {
            let mid = (lo + hi) / 2
            if points[mid].fraction < f { lo = mid + 1 } else { hi = mid }
        }
        if lo == 0 { return points[0] }
        if lo == points.count || f - points[lo - 1].fraction < points[lo].fraction - f { return points[lo - 1] }
        return points[lo]
    }
}
#endif
