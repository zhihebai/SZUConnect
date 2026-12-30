#if os(iOS)
import SwiftUI

extension ConnectionSample {
    var observationCancelled: Bool {
        completeResult == "cancelled" || appleState == "cancelled" || microsoftState == "cancelled"
    }

    var observationTitle: String {
        if observationCancelled {
            return SharedCopy.t("endpoint.cancelled")
        }
        if probeMode == nil && !online { return diagnosis.title }
        return resultTitle
    }

    var observationTone: String {
        if observationCancelled { return "neutral" }
        if isHistoricalFailure { return "warning" }
        return online ? "success" : "neutral"
    }

    var observationLabel: String {
        SharedCopy.f("workspace.recentItem", ["time": date.formatted(date: .abbreviated, time: .standard), "title": observationTitle])
    }
}

/// Equal slots represent observations, not time intervals. Height and position
/// distinguish skipped, failed and partial observations without requiring colour.
struct SampleRibbon: View {
    let samples: [ConnectionSample]
    var selected: UUID? = nil
    let select: (UUID) -> Void

    var body: some View {
        HStack(alignment: .center, spacing: 0) {
            ForEach(samples) { item in
                let tone = item.observationTone
                let partial = tone == "warning" && item.hasAnySelectedPass
                Button { select(item.id) } label: {
                    RoundedRectangle(cornerRadius: 2, style: .continuous)
                        .fill(Color.token(tone == "success" ? "routeOld" : tone == "warning" ? "routeAmber" : "routeDots"))
                        .frame(maxWidth: 20)
                        .frame(height: tone == "success" ? 18 : partial ? 11 : 5)
                        .padding(.horizontal, 2)
                        .frame(maxWidth: .infinity, minHeight: 28)
                        .overlay {
                            if item.id == selected {
                                RoundedRectangle(cornerRadius: 5).strokeBorder(.primary, lineWidth: 1.5)
                            }
                        }
                        .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .help(item.observationLabel)
                .accessibilityLabel(item.observationLabel)
                .accessibilityIdentifier("sample." + item.id.uuidString)
                .accessibilityAddTraits(item.id == selected ? .isSelected : [])
            }
        }
        .frame(maxWidth: CGFloat(samples.count) * 32, alignment: .leading)
    }
}
#endif
