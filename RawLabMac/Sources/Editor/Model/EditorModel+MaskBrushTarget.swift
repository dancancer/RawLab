import Foundation
import RawLabKit

extension EditorModel {
    /// 选中图像蒙版但已经不能再画时为 true，面板据此说明原因。
    var imageMaskBrushIsFull: Bool {
        guard let layerIndex = selectedMaskLayerIndex, selectedMaskComponent?.kind == .raster else { return false }
        return settings.localMaskSettings.imageMaskBrushIsFull(layerIndex: layerIndex, erase: maskBrushErase)
    }

    /// 光标颜色：这一笔会缩小选区时为 true。
    var maskBrushCursorErases: Bool {
        // 图像蒙版上的一笔直接决定区域去留，与它落在哪个画笔组件无关。
        if selectedMaskComponent?.kind == .raster { return maskBrushErase }
        let layer = selectedMaskLayer
        let component = selectedMaskComponent?.kind == .brush ? selectedMaskComponent : layer?.components.first { $0.kind == .brush }
        let firstEnabled = layer?.components.first { $0.enabled && $0.opacity > 0 }
        return Self.brushStrokePreviewBehavior(
            erase: maskBrushErase,
            op: component?.op ?? .add,
            componentInverted: component?.inverted ?? false,
            layerInverted: layer?.inverted ?? false,
            isFirstEnabledComponent: component.map { firstEnabled?.id == $0.id } ?? true
        ).erases
    }

    func setImageMaskFeather(layerID: String, componentID: String, feather: Double) {
        updateMaskComponent(layerID: layerID, componentID: componentID) {
            guard case .raster(let raster) = $0.payload else { return }
            $0.payload = .raster(raster.feathered(feather))
        }
    }
}

extension EditorModel.ActiveBrushPreviewState.LiveStroke {
    func committed(to stack: LocalMaskStackSettings, usedPoints: Int) -> LocalMaskStackSettings? {
        stack.committing(
            LocalMaskBrushStroke(radius: radius, feather: feather, flow: flow, density: density, autoMask: autoMask, points: points),
            to: MaskBrushTarget(layerID: layerID, componentID: componentID, erase: erase, restoreComponentID: restoreComponentID),
            usedPoints: usedPoints
        )
    }
}
