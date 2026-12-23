#include "RawViewportItem.h"

#include <QMetaObject>
#include <QQuickWindow>
#include <QSGNode>
#include <QSGSimpleTextureNode>
#include <QSGTexture>

#include <algorithm>
#include <functional>
#include <vector>

namespace rawlab {
namespace {

struct ViewportRootNode final : public QSGNode {
    QSGSimpleTextureNode* afterLayer = nullptr;
    QSGSimpleTextureNode* beforeLayer = nullptr;
    QSGSimpleTextureNode* roiLayer = nullptr;
    QSGSimpleTextureNode* clipLayer = nullptr;
    QSGSimpleTextureNode* beforeClipLayer = nullptr;
    ImportedGlTextureGuard afterDmabufGuard;
    ImportedGlTextureGuard beforeDmabufGuard;
    std::vector<ImportedGlTextureGuard> retiredGuards[2];
    uint32_t retireParity = 0u;

    void advanceRetireRing() noexcept {
        retireParity ^= 1u;
        retiredGuards[retireParity].clear();
    }

    void retireGuard(ImportedGlTextureGuard&& guard) {
        if (guard.isValid()) {
            retiredGuards[retireParity].push_back(std::move(guard));
        }
    }

    ~ViewportRootNode() override {
        // Delete child texture nodes (and their QSGTexture wrappers) BEFORE releasing native GL/EGLImage handles.
        while (QSGNode* child = firstChild()) {
            removeChildNode(child);
            delete child;
        }
        afterLayer = beforeLayer = roiLayer = clipLayer = beforeClipLayer = nullptr;
        afterDmabufGuard.reset();
        beforeDmabufGuard.reset();
        retiredGuards[0].clear();
        retiredGuards[1].clear();
    }
};

QSGTexture* createFrameTexture(
    QQuickWindow* win,
    const RenderedFrame& frame,
    ImportedGlTextureGuard& outGuard,
    bool& outUsedZeroCopy,
    bool& outImportFailed
) {
    outGuard.reset();
    outUsedZeroCopy = false;
    outImportFailed = false;
    if (frame.dmabuf && frame.dmabuf->isValid()) {
        if (QSGTexture* zcTex = LinuxDmabufSurface::importToQsgTexture(win, frame.dmabuf, outGuard)) {
            outUsedZeroCopy = true;
            return zcTex;
        }
        outImportFailed = true;
        const QImage fallback = frame.resolveCpuImage();
        if (!fallback.isNull()) {
            return win->createTextureFromImage(fallback, QQuickWindow::TextureIsOpaque);
        }
        return nullptr;
    }
    if (!frame.image.isNull()) {
        return win->createTextureFromImage(frame.image, QQuickWindow::TextureIsOpaque);
    }
    return nullptr;
}

struct PaintSnapshot {
    bool shouldClear = false;
    bool uploadNew = false;
    bool isFreshUpload = false;
    bool uploadCompare = false;
    bool clearCompare = false;
    bool uploadClip = false;
    bool uploadBeforeClip = false;
    bool clearRoi = false;
    bool uploadNewRoi = false;
    bool isFreshRoi = false;
    std::shared_ptr<const RenderedFrame> frameToUpload;
    std::shared_ptr<const RenderedFrame> activeFrame;
    std::shared_ptr<const RenderedFrame> compareToUpload;
    std::shared_ptr<const RenderedFrame> activeCompare;
    std::shared_ptr<const DetailRoiFrame> roiToUpload;
    std::shared_ptr<const DetailRoiFrame> activeRoi;
    QImage activeClipMask;
    uint64_t clipPhotoEpoch = 0u;
    uint64_t clipParamEpoch = 0u;
    bool clipIsNeutral = false;
    QImage activeBeforeClipMask;
    uint64_t beforeClipPhotoEpoch = 0u;
    uint64_t beforeClipCompareToken = 0u;
};

QSGSimpleTextureNode* attachOrUpdateLayerTexture(
    ViewportRootNode* root,
    QSGSimpleTextureNode*& slot,
    std::initializer_list<QSGSimpleTextureNode*> preceding,
    QSGTexture* tex
) {
    const bool created = (slot == nullptr);
    if (created) {
        slot = new QSGSimpleTextureNode();
        slot->setOwnsTexture(true);
    }
    slot->setTexture(tex);
    slot->setFiltering(QSGTexture::Linear);
    if (created) {
        const QSize sz = tex->textureSize();
        slot->setRect(QRectF(0.0, 0.0, 1.0, 1.0));
        slot->setSourceRect(QRectF(0.0, 0.0, static_cast<double>(sz.width()), static_cast<double>(sz.height())));
        QSGNode* anchor = nullptr;
        for (QSGSimpleTextureNode* candidate : preceding) {
            if (candidate != nullptr) anchor = candidate;
        }
        if (anchor != nullptr) {
            root->insertChildNodeAfter(slot, anchor);
        } else {
            root->prependChildNode(slot);
        }
    }
    return slot;
}

void removeLayer(ViewportRootNode* root, QSGSimpleTextureNode*& slot) {
    if (slot == nullptr) return;
    root->removeChildNode(slot);
    delete slot;
    slot = nullptr;
}

void applyFullOrHalfSlice(
    QSGSimpleTextureNode* node,
    const QRectF& targetRect,
    bool splitActive,
    bool leftSide,
    double splitPos
) {
    if (node == nullptr || node->texture() == nullptr) return;
    const QSize sz = node->texture()->textureSize();
    const double texW = static_cast<double>(sz.width());
    const double texH = static_cast<double>(sz.height());
    if (!splitActive) {
        node->setRect(targetRect);
        node->setSourceRect(QRectF(0.0, 0.0, texW, texH));
        return;
    }
    const double s = std::clamp(splitPos, 0.05, 0.95);
    if (leftSide) {
        node->setRect(QRectF(targetRect.x(), targetRect.y(), s * targetRect.width(), targetRect.height()));
        node->setSourceRect(QRectF(0.0, 0.0, s * texW, texH));
    } else {
        node->setRect(QRectF(targetRect.x() + s * targetRect.width(), targetRect.y(),
                             (1.0 - s) * targetRect.width(), targetRect.height()));
        node->setSourceRect(QRectF(s * texW, 0.0, (1.0 - s) * texW, texH));
    }
}

void syncOverlayTextureLayer(
    QQuickWindow* win,
    ViewportRootNode* root,
    QSGSimpleTextureNode*& slot,
    std::initializer_list<QSGSimpleTextureNode*> preceding,
    bool visible,
    bool uploadFlag,
    const QImage& activeImage,
    const QRectF& targetRect,
    bool splitActive,
    bool leftSide,
    double splitPos
) {
    if (!visible || activeImage.isNull()) {
        removeLayer(root, slot);
        return;
    }
    if (!uploadFlag && slot == nullptr) uploadFlag = true;
    if (uploadFlag) {
        const QImage uploadImg = (activeImage.format() == QImage::Format_RGBA8888_Premultiplied)
            ? activeImage
            : activeImage.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
        QSGTexture* tex = win->createTextureFromImage(uploadImg);
        if (tex == nullptr) return;
        (void)attachOrUpdateLayerTexture(root, slot, preceding, tex);
    }
    applyFullOrHalfSlice(slot, targetRect, splitActive, leftSide, splitPos);
}

void syncBeforeLayer(
    QQuickWindow* win,
    ViewportRootNode* root,
    bool splitActive,
    PaintSnapshot& snap,
    const QRectF& targetRect,
    double splitPos,
    std::atomic<uint64_t>& zcUploads,
    std::atomic<uint64_t>& hostUploads,
    const std::function<void()>& onImportFailed
) {
    if (!splitActive) {
        removeLayer(root, root->beforeLayer);
        root->retireGuard(std::move(root->beforeDmabufGuard));
        return;
    }
    if (!snap.uploadCompare && root->beforeLayer == nullptr) {
        snap.compareToUpload = snap.activeCompare;
        snap.uploadCompare = true;
    }
    if (snap.uploadCompare && snap.compareToUpload) {
        ImportedGlTextureGuard newGuard;
        bool usedZeroCopy = false;
        bool importFailed = false;
        QSGTexture* cmpTex = createFrameTexture(win, *snap.compareToUpload, newGuard, usedZeroCopy, importFailed);
        if (importFailed && onImportFailed) onImportFailed();
        if (cmpTex != nullptr) {
            ImportedGlTextureGuard prevGuard = std::move(root->beforeDmabufGuard);
            (void)attachOrUpdateLayerTexture(root, root->beforeLayer, {root->afterLayer}, cmpTex);
            root->beforeDmabufGuard = std::move(newGuard);
            root->retireGuard(std::move(prevGuard));
            if (usedZeroCopy) zcUploads.fetch_add(1u, std::memory_order_release);
            else hostUploads.fetch_add(1u, std::memory_order_release);
        }
    }
    applyFullOrHalfSlice(root->beforeLayer, targetRect, true, true, splitPos);
}

void syncDetailRoiLayer(
    QQuickWindow* win,
    ViewportRootNode* root,
    bool roiValid,
    bool splitActive,
    double splitPos,
    PaintSnapshot& snap,
    const QRectF& targetRect,
    const std::function<void(quint64, quint64)>& onFreshUploaded
) {
    const double effRoiX0 = roiValid ? (splitActive ? std::max(snap.activeRoi->normX0, splitPos) : snap.activeRoi->normX0) : 1.0;
    if (!roiValid || effRoiX0 >= snap.activeRoi->normX1) {
        removeLayer(root, root->roiLayer);
        return;
    }
    if (!snap.uploadNewRoi && root->roiLayer == nullptr) {
        snap.roiToUpload = snap.activeRoi;
        snap.uploadNewRoi = true;
    }
    if (snap.uploadNewRoi && snap.roiToUpload) {
        QSGTexture* roiTex = win->createTextureFromImage(snap.roiToUpload->image, QQuickWindow::TextureIsOpaque);
        if (roiTex != nullptr) {
            (void)attachOrUpdateLayerTexture(root, root->roiLayer, {root->afterLayer, root->beforeLayer}, roiTex);
            if (snap.isFreshRoi && onFreshUploaded) {
                onFreshUploaded(snap.roiToUpload->photoEpoch, snap.roiToUpload->paramEpoch);
            }
        }
    }
    if (root->roiLayer != nullptr && root->roiLayer->texture() != nullptr) {
        const double spanX = snap.activeRoi->normX1 - snap.activeRoi->normX0;
        const double fracStart = spanX > 1e-6 ? std::clamp((effRoiX0 - snap.activeRoi->normX0) / spanX, 0.0, 1.0) : 0.0;
        const QSize roiSz = root->roiLayer->texture()->textureSize();
        root->roiLayer->setRect(QRectF(
            targetRect.x() + effRoiX0 * targetRect.width(),
            targetRect.y() + snap.activeRoi->normY0 * targetRect.height(),
            (snap.activeRoi->normX1 - effRoiX0) * targetRect.width(),
            (snap.activeRoi->normY1 - snap.activeRoi->normY0) * targetRect.height()
        ));
        root->roiLayer->setSourceRect(QRectF(
            fracStart * static_cast<double>(roiSz.width()),
            0.0,
            (1.0 - fracStart) * static_cast<double>(roiSz.width()),
            static_cast<double>(roiSz.height())
        ));
    }
}

bool syncAfterLayerUpload(
    QQuickWindow* win,
    ViewportRootNode*& root,
    PaintSnapshot& snap,
    std::atomic<uint64_t>& zcUploads,
    std::atomic<uint64_t>& hostUploads,
    const std::function<void(const RenderedFrame&)>& onFreshUploaded,
    const std::function<void()>& onImportFailed
) {
    if (!snap.uploadNew && (root == nullptr || root->afterLayer == nullptr) && snap.activeFrame) {
        snap.frameToUpload = snap.activeFrame;
        snap.uploadNew = true;
    }
    if (!snap.uploadNew || !snap.frameToUpload) return true;
    ImportedGlTextureGuard newGuard;
    bool usedZeroCopy = false;
    bool importFailed = false;
    QSGTexture* tex = createFrameTexture(win, *snap.frameToUpload, newGuard, usedZeroCopy, importFailed);
    if (importFailed && onImportFailed) onImportFailed();
    if (tex == nullptr) return false;
    if (root == nullptr) root = new ViewportRootNode();
    ImportedGlTextureGuard prevGuard = std::move(root->afterDmabufGuard);
    (void)attachOrUpdateLayerTexture(root, root->afterLayer, {}, tex);
    root->afterDmabufGuard = std::move(newGuard);
    root->retireGuard(std::move(prevGuard));
    if (usedZeroCopy) zcUploads.fetch_add(1u, std::memory_order_release);
    else hostUploads.fetch_add(1u, std::memory_order_release);
    if (snap.isFreshUpload && onFreshUploaded) onFreshUploaded(*snap.frameToUpload);
    return true;
}

}  // namespace

QSGNode* RawViewportItem::updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*) {
    QQuickWindow* win = window();
    if (win == nullptr) return oldNode;
    if (!dmabufProbedOnRenderThread_.load(std::memory_order_acquire)) {
        probeAndNotifyDmabufCapability(win);
    }

    PaintSnapshot snap;
    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        if (clearPending_) {
            snap.shouldClear = true;
            clearPending_ = compareClearPending_ = roiClearPending_ = false;
        } else {
            if (frameDirty_ && pendingFrame_) {
                snap.frameToUpload = pendingFrame_;
                displayedFrame_ = std::move(pendingFrame_);
                frameDirty_ = false;
                snap.uploadNew = snap.isFreshUpload = true;
            }
            snap.activeFrame = displayedFrame_;

            if (compareClearPending_) {
                snap.clearCompare = true;
                compareClearPending_ = false;
            } else if (compareFrameDirty_ && pendingCompareFrame_) {
                snap.compareToUpload = pendingCompareFrame_;
                displayedCompareFrame_ = std::move(pendingCompareFrame_);
                compareFrameDirty_ = false;
                snap.uploadCompare = true;
            }
            snap.activeCompare = displayedCompareFrame_;

            if (clippingMaskDirty_ && !pendingClippingMask_.isNull()) {
                displayedClippingMask_ = std::move(pendingClippingMask_);
                pendingClippingMask_ = QImage();
                clippingMaskDirty_ = false;
                snap.uploadClip = true;
            }
            snap.activeClipMask = displayedClippingMask_;
            snap.clipPhotoEpoch = clippingMaskPhotoEpoch_;
            snap.clipParamEpoch = clippingMaskParamEpoch_;
            snap.clipIsNeutral = clippingMaskIsNeutral_;

            if (beforeClippingMaskDirty_ && !pendingBeforeClippingMask_.isNull()) {
                displayedBeforeClippingMask_ = std::move(pendingBeforeClippingMask_);
                pendingBeforeClippingMask_ = QImage();
                beforeClippingMaskDirty_ = false;
                snap.uploadBeforeClip = true;
            }
            snap.activeBeforeClipMask = displayedBeforeClippingMask_;
            snap.beforeClipPhotoEpoch = beforeClippingPhotoEpoch_;
            snap.beforeClipCompareToken = beforeClippingCompareToken_;

            if (roiClearPending_) {
                snap.clearRoi = true;
                roiClearPending_ = false;
            } else if (roiDirty_ && pendingRoi_) {
                snap.roiToUpload = pendingRoi_;
                displayedRoi_ = std::move(pendingRoi_);
                roiDirty_ = false;
                snap.uploadNewRoi = snap.isFreshRoi = true;
            }
            snap.activeRoi = displayedRoi_;
        }
    }

    if (snap.shouldClear) { delete oldNode; return nullptr; }

    auto* root = static_cast<ViewportRootNode*>(oldNode);
    if (root != nullptr) {
        root->advanceRetireRing();
    }
    auto onImportFailed = [this] { handleDmabufImportFailureOnRenderThread(); };
    const bool afterOk = syncAfterLayerUpload(
        win, root, snap, zeroCopyUploadCount_, hostImageUploadCount_,
        [this](const RenderedFrame& f) {
            const quint64 photoEpoch = f.photoEpoch;
            const quint64 paramEpoch = f.paramEpoch;
            const bool interactive = f.interactive;
            const int imgW = f.frameWidth();
            const int imgH = f.frameHeight();
            const int logW = f.nativeWidth > 0u ? static_cast<int>(f.nativeWidth) : imgW;
            const int logH = f.nativeHeight > 0u ? static_cast<int>(f.nativeHeight) : imgH;
            QMetaObject::invokeMethod(
                this,
                [this, photoEpoch, paramEpoch, interactive, imgW, imgH, logW, logH] {
                    notifyUploadedOnGuiThread(photoEpoch, paramEpoch, interactive, imgW, imgH, logW, logH);
                },
                Qt::QueuedConnection
            );
        },
        onImportFailed
    );
    if (!afterOk && root == nullptr) return nullptr;

    if (root == nullptr || !snap.activeFrame) return root;

    const int logW = snap.activeFrame->nativeWidth > 0u ? static_cast<int>(snap.activeFrame->nativeWidth) : snap.activeFrame->frameWidth();
    const int logH = snap.activeFrame->nativeHeight > 0u ? static_cast<int>(snap.activeFrame->nativeHeight) : snap.activeFrame->frameHeight();
    const QRectF targetRect = computeTargetRect(logW, logH);
    const bool splitActive = splitCompareActive_ && !snap.clearCompare && snap.activeCompare &&
                             !snap.activeFrame->isMaskPreview &&
                             snap.activeCompare->photoEpoch == snap.activeFrame->photoEpoch;
    const double s = std::clamp(splitPosition_, 0.05, 0.95);

    applyFullOrHalfSlice(root->afterLayer, targetRect, splitActive, false, s);
    syncBeforeLayer(win, root, splitActive, snap, targetRect, s, zeroCopyUploadCount_, hostImageUploadCount_, onImportFailed);

    const bool roiValid = !snap.clearRoi && snap.activeRoi && !snap.activeFrame->isMaskPreview &&
                          snap.activeRoi->photoEpoch == snap.activeFrame->photoEpoch &&
                          snap.activeRoi->paramEpoch == snap.activeFrame->paramEpoch;
    syncDetailRoiLayer(
        win, root, roiValid, splitActive, s, snap, targetRect,
        [this](quint64 rPhoto, quint64 rParam) {
            QMetaObject::invokeMethod(
                this,
                [this, rPhoto, rParam] { notifyRoiUploadedOnGuiThread(rPhoto, rParam); },
                Qt::QueuedConnection
            );
        }
    );

    const bool showAfterClip = clippingOverlayVisible_ && !snap.activeFrame->isMaskPreview &&
                               !snap.activeClipMask.isNull() &&
                               snap.clipPhotoEpoch == snap.activeFrame->photoEpoch &&
                               snap.clipParamEpoch == snap.activeFrame->paramEpoch &&
                               snap.clipIsNeutral == snap.activeFrame->isNeutralCompare;
    syncOverlayTextureLayer(
        win, root, root->clipLayer, {root->afterLayer, root->beforeLayer, root->roiLayer},
        showAfterClip, snap.uploadClip, snap.activeClipMask, targetRect, splitActive, false, s
    );

    const bool showBeforeClip = splitActive && clippingOverlayVisible_ &&
                                !snap.activeBeforeClipMask.isNull() &&
                                snap.beforeClipPhotoEpoch == snap.activeCompare->photoEpoch &&
                                snap.beforeClipCompareToken == snap.activeCompare->compareToken;
    syncOverlayTextureLayer(
        win, root, root->beforeClipLayer, {root->afterLayer, root->beforeLayer, root->roiLayer, root->clipLayer},
        showBeforeClip, snap.uploadBeforeClip, snap.activeBeforeClipMask, targetRect, true, true, s
    );

    return root;
}

}  // namespace rawlab
