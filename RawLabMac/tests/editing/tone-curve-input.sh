#!/bin/bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
source "$ROOT/RawLabMac/tests/lib/compile.sh"
rawlab_mac_make_temp_dir OUT rawlab-tone-curve-input
rawlab_mac_compile_native render-engine "$OUT/swiftpm" "$OUT/test" -- \
    -O "$ROOT/Shared/RawLabAppleUI/RGBHistogramView.swift" \
    "$ROOT/Shared/RawLabAppleUI/ToneCurveCanvas.swift" \
    "$ROOT/Shared/RawLabAppleUI/ToneCurveEditor.swift" \
    "$ROOT/RawLabMac/Sources/Inputs/ParameterValueField.swift" \
    "$ROOT/RawLabMac/Sources/Editor/View/AdjustmentRow.swift" \
    "$ROOT/RawLabMac/Sources/Controls/MacToneCurveCoordinateBar.swift" \
    "$ROOT/RawLabMac/Sources/Controls/MacToneCurveControls.swift" \
    "$ROOT/RawLabMac/Sources/Agent/AgentProtocolModels.swift" \
    "$ROOT/RawLabMac/Sources/Agent/AgentProtocolModels+MasterRecipe.swift" \
    "$ROOT/RawLabMac/Sources/Agent/AgentV25AdvancedMapper.swift" \
    "$ROOT/RawLabMac/Sources/Agent/AgentV25AdvancedMapper+Masks.swift" \
    "$ROOT/RawLabMac/Sources/Agent/AgentV25AdvancedMapper+ToneCurve.swift" \
    "$ROOT/RawLabMac/Sources/Agent/DarkroomSkillGuide.swift" \
    "$ROOT/RawLabMac/Sources/Agent/AgentKeychainStore.swift" \
    "$ROOT/RawLabMac/Sources/Agent/AgentVlmClient.swift" \
    "$ROOT/RawLabMac/Sources/Agent/DarkroomAgentOrchestrator.swift" \
    "$ROOT/RawLabMac/tests/editing/ToneCurveInputTests.swift" \
    -Xlinker -rpath -Xlinker "$(pkg-config --variable=libdir opencv4)"
"$OUT/test"
