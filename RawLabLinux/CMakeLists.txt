cmake_minimum_required(VERSION 3.21)
project(RawLabLinux LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Qt 会让应用链接 OpenGL::GL。CMake 默认把它换成 libOpenGL.so.0，而 Ubuntu 26.04 桌面不预装这个库，应用打不开；
# LEGACY 指 libGL.so.1，与官方 Qt 自己的库一致。
set(OpenGL_GL_PREFERENCE LEGACY)
# Ubuntu 24.04 软件源只有 Qt 6.4，build.sh 用 aqtinstall 装官方 Qt 后经 CMAKE_PREFIX_PATH 传入。
find_package(Qt6 6.8 REQUIRED COMPONENTS DBus Gui Network Qml Quick QuickControls2 Test)
find_package(ZLIB REQUIRED)
qt_standard_project_setup(REQUIRES 6.8)

# 宿主只能走冻结 C ABI：头文件目录只暴露 ffi/，库取自已构建好的 lutools Linux 目录，不在这里重编核心。
set(RAWLAB_LUTOOLS_BUILD_DIR "" CACHE PATH "lutools Linux build directory that holds libsony2fuji.so")
set(RAWLAB_SONY2FUJI_LIBRARY "${RAWLAB_LUTOOLS_BUILD_DIR}/libsony2fuji.so")
if(NOT EXISTS "${RAWLAB_SONY2FUJI_LIBRARY}")
    message(FATAL_ERROR "${RAWLAB_SONY2FUJI_LIBRARY} not found; build lutools first "
                        "(lutools/platform/linux/verify-headless.sh) or set RAWLAB_LUTOOLS_BUILD_DIR")
endif()
add_library(rawlab_sony2fuji SHARED IMPORTED)
set_target_properties(rawlab_sony2fuji PROPERTIES
    IMPORTED_LOCATION "${RAWLAB_SONY2FUJI_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/../lutools/include/sony2fuji/ffi"
)

# USB 联机对着系统 libgphoto2 的头文件编译，运行时才 dlopen，不链接。
# AUTO：找不到头文件就编译成“此构建不支持”的版本；ON：找不到即报错（CI 用）；OFF：不编译。
set(RAWLAB_GPHOTO2 AUTO CACHE STRING "Build USB tethering against the libgphoto2 headers: AUTO, ON or OFF")
if(NOT RAWLAB_GPHOTO2 STREQUAL "OFF")
    find_path(GPHOTO2_INCLUDE_DIR gphoto2/gphoto2-camera.h)
endif()
if(NOT RAWLAB_GPHOTO2 STREQUAL "OFF" AND GPHOTO2_INCLUDE_DIR)
    set(RAWLAB_GPHOTO2_SOURCES Tether/GphotoLibrary.h Tether/GphotoLibrary.cpp Tether/GphotoUsbTransport.cpp)
    message(STATUS "USB tethering: libgphoto2 headers in ${GPHOTO2_INCLUDE_DIR}")
elseif(RAWLAB_GPHOTO2 STREQUAL "ON")
    message(FATAL_ERROR "USB tethering needs the libgphoto2 headers (Debian/Ubuntu: apt install libgphoto2-dev)")
else()
    set(RAWLAB_GPHOTO2_SOURCES Tether/GphotoUsbTransport+Unsupported.cpp)
    message(STATUS "USB tethering: built without support; install libgphoto2-dev to enable it")
endif()

qt_add_library(rawlab_linux_core STATIC
    Bridge/Camera/CameraLink.h
    Bridge/Camera/CameraLink.cpp
    Bridge/Camera/CameraPhotoModel.h
    Bridge/Camera/CameraPhotoModel.cpp
    Bridge/Camera/CameraProblem.h
    Bridge/Camera/CameraProblem.cpp
    Bridge/Camera/CameraStrings.h
    Bridge/Camera/CameraWorkspaceController.h
    Bridge/Camera/CameraWorkspaceController.cpp
    Bridge/DesktopChromeStrings.h
    Bridge/SystemProxyFactory.h
    Bridge/Updates/UpdateController.h
    Bridge/Updates/UpdateController.cpp
    Bridge/LocalizedText.h
    Bridge/LocalizedText.cpp
    Bridge/CurveColorTypes.h
    Bridge/CurveColorTypes.cpp
    Bridge/DetailEffectsTypes.h
    Bridge/DetailEffectsTypes.cpp
    Bridge/GeometryOpticsTypes.h
    Bridge/GeometryOpticsTypes.cpp
    Bridge/LocalTools/LocalMaskTypes.h
    Bridge/LocalTools/LocalMaskTypes.cpp
    Bridge/LocalTools/LocalMaskJson.cpp
    Bridge/LocalTools/LocalMaskProjection.cpp
    Bridge/LocalTools/LocalMaskBrushTarget.h
    Bridge/LocalTools/LocalMaskBrushTarget.cpp
    Bridge/LocalTools/SpotHealTypes.h
    Bridge/LocalTools/SpotHealTypes.cpp
    Bridge/Rfb1Encoder.h
    Bridge/Rfb1Encoder.cpp
    Bridge/Rfb1Encoder+CurveColor.cpp
    Bridge/Rfb1Encoder+GeometryOptics.cpp
    Bridge/LocalTools/Rfb1Encoder+LocalTools.cpp
    Bridge/CatalogModels.h
    Bridge/CatalogModels.cpp
    Bridge/Recipes/MasterRecipeHelpers.h
    Bridge/Recipes/MasterRecipeHelpers.cpp
    Bridge/Recipes/LookBrowserController.h
    Bridge/Recipes/LookBrowserController.cpp
    Bridge/Recipes/LookPreviewCache.h
    Bridge/Recipes/LookPreviewCache.cpp
    Bridge/Recipes/LookPreviewController.h
    Bridge/Recipes/LookPreviewController.cpp
    Bridge/Recipes/LookPreviewImageItem.h
    Bridge/Recipes/LookPreviewImageItem.cpp
    Bridge/Recipes/DevelopWorker+LookPreviews.cpp
    Bridge/Ui/ParameterInputGuard.h
    Bridge/Ui/ParameterInputGuard.cpp
    Bridge/Ui/ToneCurveInteraction.h
    Bridge/Ui/ToneCurveInteraction.cpp Bridge/Ui/ToneCurveParametricInteraction.cpp
    Bridge/Ui/ToneCurveController.h
    Bridge/Ui/ToneCurveController.cpp
    Bridge/Ui/LocalMaskCurveController.h
    Bridge/Ui/LocalMaskCurveController.cpp
    Bridge/CanonicalRecipeBuilder.cpp
    Bridge/EditHistoryLedger.h
    Bridge/EditHistoryLedger.cpp
    Bridge/EditStoreBridge.h
    Bridge/EditStoreBridge.cpp
    Bridge/Store/SharedEditStore.h
    Bridge/Store/SharedEditStore.cpp
    Bridge/Store/EditStoreServices.h
    Bridge/Store/EditStoreServices.cpp
    Bridge/Store/PhotoIdentityController.h
    Bridge/Store/PhotoIdentityController.cpp
    Bridge/Store/EditStoreBridge+RecordCodec.cpp
    Bridge/EditStoreBridge+CurveColor.cpp
    Bridge/EditStoreBridge+DetailEffects.cpp
    Bridge/EditStoreBridge+GeometryOptics.cpp
    Bridge/LocalTools/EditStoreBridge+LocalTools.cpp
    Bridge/EditStoreBridge+Async.cpp
    Bridge/EditStoreBridge+Agent.cpp
    Agent/AgentProtocolTypes.h
    Agent/AgentIpcServer.h
    Agent/AgentIpcServer.cpp
    Agent/AgentMaskMapper.h
    Agent/AgentMaskMapper.cpp
    Agent/AgentParameterMapper.h
    Agent/AgentParameterMapper.cpp
    Agent/AgentScopesHelper.h
    Agent/AgentScopesHelper.cpp
    Agent/AgentSessionController.h
    Agent/AgentSessionController.cpp
    Agent/AgentController.h
    Agent/AgentController.cpp
    Agent/AgentController+PreviewScopes.cpp
    Bridge/AiDenoise/AiModelTypes.h
    Bridge/AiDenoise/AiModelCatalog.h
    Bridge/AiDenoise/AiModelCatalog.cpp
    Bridge/AiDenoise/AiModelArchive.h
    Bridge/AiDenoise/AiModelArchive.cpp
    Bridge/AiDenoise/AiModelDownload.h
    Bridge/AiDenoise/AiModelDownload.cpp
    Bridge/AiDenoise/AiModelStore.h
    Bridge/AiDenoise/AiModelStore.cpp
    Bridge/AiDenoise/AiTaskQueue.h
    Bridge/AiDenoise/AiTaskQueue.cpp
    Bridge/AiDenoise/AiDenoiseState.h
    Bridge/AiDenoise/AiDenoiseState.cpp
    Bridge/AiDenoise/AiDenoiseCore.h
    Bridge/AiDenoise/AiDenoiseCore.cpp
    Bridge/AiDenoise/AiExportPreparer.h
    Bridge/AiDenoise/AiExportPreparer.cpp
    Bridge/AiDenoise/AiDenoiseController.h
    Bridge/AiDenoise/AiDenoiseController.cpp
    Bridge/AiDenoise/AiDenoiseController+Photo.cpp
    Bridge/AutoAdjust/AutoAdjustTypes.h
    Bridge/AutoAdjust/AutoAdjustCore.cpp
    Bridge/AutoAdjust/AutoAdjustController.h
    Bridge/AutoAdjust/AutoAdjustController.cpp
    Bridge/AutoAdjust/DevelopWorker+AutoAdjust.cpp
    Bridge/DevelopWorker.h
    Bridge/DevelopWorker.cpp
    Bridge/DevelopWorker+DmabufSurface.cpp
    Bridge/DevelopWorker+PoolAndOverlay.cpp
    Bridge/LocalTools/DevelopWorker+LocalTools.cpp
    Bridge/LocalTools/LocalToolsController.h
    Bridge/LocalTools/LocalToolsController.cpp
    Bridge/LocalTools/LocalToolsController+Adjustments.cpp
    Bridge/LocalTools/LocalToolsController+Brush.cpp
    Bridge/LocalTools/LocalToolsController+Layers.cpp
    Bridge/LocalTools/LocalToolsController+SpotHeal.cpp
    Bridge/LocalTools/LocalToolsController+SubjectMask.cpp
    Bridge/LocalTools/LocalToolsController+ObjectMask.cpp
    Bridge/SubjectMask/SubjectMaskTypes.h
    Bridge/SubjectMask/SubjectMaskModels.h
    Bridge/SubjectMask/SubjectMaskModels.cpp
    Bridge/SubjectMask/SubjectMaskLensMark.h
    Bridge/SubjectMask/SubjectMaskLensMark.cpp
    Bridge/SubjectMask/SubjectMaskState.h
    Bridge/SubjectMask/SubjectMaskState.cpp
    Bridge/SubjectMask/SubjectMaskCore.h
    Bridge/SubjectMask/SubjectMaskCore.cpp
    Bridge/SubjectMask/SubjectMaskController.h
    Bridge/SubjectMask/SubjectMaskController.cpp
    Bridge/ObjectMask/ObjectSelection.h
    Bridge/ObjectMask/ObjectSelection.cpp
    Bridge/ObjectMask/ObjectSelectState.h
    Bridge/ObjectMask/ObjectSelectState.cpp
    Bridge/ObjectMask/ObjectMaskModel.h
    Bridge/ObjectMask/ObjectMaskModel.cpp
    Bridge/ObjectMask/ObjectMaskCore.h
    Bridge/ObjectMask/ObjectMaskCore.cpp
    Bridge/ObjectMask/ObjectMaskRunner.h
    Bridge/ObjectMask/ObjectMaskRunner.cpp
    Bridge/ObjectMask/ObjectMaskOverlayWorker.h
    Bridge/ObjectMask/ObjectMaskOverlayWorker.cpp
    Bridge/ObjectMask/ObjectMaskController.h
    Bridge/ObjectMask/ObjectMaskController.cpp
    Bridge/Workflow/AdjustmentTransferBridge.h
    Bridge/Workflow/AdjustmentTransferBridge.cpp
    Bridge/Workflow/AdjustmentTransferBridge+Apply.cpp
    Bridge/Workflow/PresetStoreBridge.h
    Bridge/Workflow/PresetStoreBridge.cpp
    Bridge/Workflow/BatchExportRunner.h
    Bridge/Workflow/BatchExportRunner.cpp
    Bridge/Workflow/WorkflowController.h
    Bridge/Workflow/WorkflowController.cpp
    Bridge/Workflow/WorkflowController+BatchExport.cpp
    Bridge/Workflow/WorkflowController+TransferJson.cpp
    Bridge/Loupe/ExifMetadataFormatter.h
    Bridge/Loupe/ExifMetadataFormatter.cpp
    Bridge/Loupe/LoupeController.h
    Bridge/Loupe/LoupeController.cpp
    Bridge/Loupe/DevelopWorker+ColorLoupe.cpp
    Bridge/Loupe/DevelopController+Loupe.cpp
    Bridge/DevelopController.h
    Bridge/DevelopController.cpp
    Bridge/DevelopController+History.cpp
    Bridge/DevelopController+CurveColor.cpp
    Bridge/DevelopController+DetailEffects.cpp
    Bridge/DevelopController+GeometryOptics.cpp
    Bridge/DevelopController+OverlayPrefetch.cpp
    Bridge/DevelopController+PersistenceExport.cpp
    Bridge/DevelopController+Workspace.cpp
    Tether/CameraTypes.h
    Tether/CameraTransport.h
    Tether/CameraImportManifest.h
    Tether/CameraImportManifest.cpp
    Tether/CameraImportStore.h
    Tether/CameraImportStore.cpp
    Tether/CameraTetherSession.h
    Tether/CameraTetherSession.cpp
    Tether/CameraTetherSession+Previews.cpp
    Tether/UsbDeviceHolder.h
    Tether/UsbDeviceHolder.cpp
    Tether/GphotoUsbTransport.h
    Tether/Sony/SonyAccessStore.h
    Tether/Sony/SonyAccessStore.cpp
    Tether/Sony/SonyPtpipConnection.h
    Tether/Sony/SonyPtpipConnection.cpp
    Tether/Sony/SonySshTunnel.h
    Tether/Sony/SonySshTunnel.cpp
    Tether/Sony/SonyWifiImportTransport.h
    Tether/Sony/SonyWifiImportTransport.cpp
    ${RAWLAB_GPHOTO2_SOURCES}
    Viewport/CameraImageItem.h
    Viewport/CameraImageItem.cpp
    Viewport/ColorWheelItem.h
    Viewport/ColorWheelItem.cpp
    Viewport/CropOverlayItem.h
    Viewport/CropOverlayItem.cpp
    Viewport/LinuxColorMonitor.h
    Viewport/LinuxColorMonitor.cpp
    Viewport/LinuxDmabufSurface.h
    Viewport/LinuxDmabufSurface.cpp
    Viewport/LocalToolsProjection.h
    Viewport/LocalToolsOverlayItem.h
    Viewport/LocalToolsOverlayItem.cpp
    Viewport/ObjectSelectOverlay.h
    Viewport/ObjectSelectOverlay.cpp
    Viewport/HistogramCurves.h
    Viewport/HistogramItem.h
    Viewport/HistogramItem.cpp
    Viewport/RawViewportItem.h
    Viewport/RawViewportItem.cpp
    Viewport/RawViewportItem+SceneGraph.cpp
    Viewport/ToneCurveCanvasItem.h
    Viewport/ToneCurveCanvasItem.cpp Viewport/ToneCurveCanvasItem+Paint.cpp
    Workspace/WorkspaceFolderModel.h
    Workspace/WorkspaceFolderModel.cpp
    Workspace/PhotoFileIdentity.h
    Workspace/PhotoMarkStore.h
    Workspace/PhotoMarkStore.cpp
    Workspace/XmpSidecarMetadata.h
    Workspace/XmpSidecarMetadata.cpp
    Workspace/ThumbnailCache.h
    Workspace/ThumbnailCache.cpp
    Workspace/ExternalStoreWatcher.h
    Workspace/ExternalStoreWatcher.cpp
)
set_source_files_properties(Qml/controls/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
qt_add_qml_module(rawlab_linux_core
    URI RawLabLinux
    VERSION 1.0
    OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/RawLabLinux"
    QML_FILES
        Qml/Main.qml
        Qml/camera/CameraLayer.qml
        Qml/camera/CameraWorkspace.qml
        Qml/camera/CameraConnectPanel.qml
        Qml/camera/CameraNotices.qml
        Qml/camera/CameraPhotoGrid.qml
        Qml/camera/CameraImportBar.qml
        Qml/camera/CameraTetherView.qml
        Qml/camera/CameraPreviewOverlay.qml
        Qml/camera/CameraAccessDialog.qml
        Qml/camera/CameraHeldPhotoDialog.qml
        Qml/camera/CameraButton.qml
        Qml/controls/Theme.qml
        Qml/controls/CollapsibleSection.qml
        Qml/controls/FlatButton.qml
        Qml/controls/DarkComboBox.qml
        Qml/controls/EditorIcon.qml
        Qml/controls/ToolbarIconButton.qml
        Qml/controls/WorkspaceModeButton.qml
        Qml/controls/ParameterRow.qml
        Qml/controls/ToneCurveHeaderIcon.qml
        Qml/controls/ToneCurveCoordinateBar.qml
        Qml/controls/ToneCurveContextMenu.qml
        Qml/controls/DarkSwitch.qml
        Qml/controls/DockSplitter.qml
        Qml/workspace/MenuBarRow.qml
        Qml/workspace/ToolbarRow.qml
        Qml/workspace/LibraryDock.qml
        Qml/workspace/SelectionContactSheet.qml
        Qml/workspace/LooksPanel.qml
        Qml/workspace/AnalogPanel.qml
        Qml/workspace/LightPanel.qml
        Qml/workspace/ToneCurveCard.qml
        Qml/workspace/ColorPanel.qml
        Qml/workspace/HslMixerCard.qml
        Qml/workspace/ColorGradingCard.qml
        Qml/workspace/CaptureSharpeningCard.qml
        Qml/workspace/DetailPanel.qml
        Qml/workspace/EffectsPanel.qml
        Qml/workspace/GeometryPanel.qml
        Qml/workspace/OpticsCard.qml
        Qml/local/LocalMasksPanel.qml
        Qml/local/MaskAutoSelectButtons.qml
        Qml/local/MaskComponentEditor.qml
        Qml/local/MaskIsolationBanner.qml
        Qml/local/MaskLayerActionMenu.qml
        Qml/local/SubjectSelectRow.qml
        Qml/local/ObjectSelectPanTip.qml
        Qml/local/ObjectSelectRow.qml
        Qml/local/ImageMaskSection.qml
        Qml/local/LayerOffNotice.qml
        Qml/local/MaskAdjustmentsEditor.qml
        Qml/local/SpotHealPanel.qml
        Qml/workflow/UserPresetsSection.qml
        Qml/workflow/PresetSaveDialog.qml
        Qml/workflow/CopyPasteScopeDialog.qml
        Qml/workflow/FilterCullBar.qml
        Qml/workflow/BatchExportDialog.qml
        Qml/loupe/DisplayColorPopup.qml
        Qml/loupe/SplitCompareOverlay.qml
        Qml/loupe/FocusPointOverlay.qml
        Qml/loupe/SoftProofBanner.qml
        Qml/loupe/ExifInfoCard.qml
        Qml/loupe/ShortcutsDialog.qml
        Qml/agent/AgentTakeoverConfirmDialog.qml
        Qml/agent/AgentTakeoverBanner.qml
        Qml/agent/AgentSettingsPopup.qml
        Qml/ai/AiActionButton.qml
        Qml/ai/AiProgressBar.qml
        Qml/ai/AiDenoiseSection.qml
        Qml/ai/AiModelDialog.qml
        Qml/ai/SubjectModelSection.qml
        Qml/ai/ObjectModelSection.qml
        Qml/ai/AiCanvasStatus.qml
        Qml/workspace/AboutPopup.qml
        Qml/workspace/ProcessingPopup.qml
        Qml/workspace/ExportDialog.qml
        Qml/workspace/ExternalReloadBanner.qml
        Qml/workspace/PhotoContentChangedDialog.qml
        Qml/workspace/StoreRecoveryBanner.qml
        Qml/workspace/InspectorDock.qml
        Qml/workspace/StatusBarRow.qml
        Qml/workspace/WelcomeView.qml
)
# 模型目录编译进程序，安装包里不会缺这份清单，也不会读到别的版本。
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/../Shared/ai-models/catalog.json"
    PROPERTIES QT_RESOURCE_ALIAS catalog.json)
qt_add_resources(rawlab_linux_core rawlab_ai_models
    PREFIX "/rawlab/ai-models"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/../Shared/ai-models/catalog.json"
)
target_include_directories(rawlab_linux_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/Agent"
    "${CMAKE_CURRENT_SOURCE_DIR}/Bridge"
    "${CMAKE_CURRENT_SOURCE_DIR}/Bridge/AutoAdjust"
    "${CMAKE_CURRENT_SOURCE_DIR}/Bridge/Camera"
    "${CMAKE_CURRENT_SOURCE_DIR}/Bridge/ObjectMask"
    "${CMAKE_CURRENT_SOURCE_DIR}/Bridge/Recipes"
    "${CMAKE_CURRENT_SOURCE_DIR}/Bridge/SubjectMask"
    "${CMAKE_CURRENT_SOURCE_DIR}/Bridge/Ui"
    "${CMAKE_CURRENT_SOURCE_DIR}/Bridge/Updates"
    "${CMAKE_CURRENT_SOURCE_DIR}/Viewport"
    "${CMAKE_CURRENT_SOURCE_DIR}/Workspace"
)
if(RAWLAB_GPHOTO2_SOURCES MATCHES "GphotoLibrary")
    target_include_directories(rawlab_linux_core PRIVATE "${GPHOTO2_INCLUDE_DIR}")
endif()
get_filename_component(_rawlab_linux_repo "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
target_compile_options(rawlab_linux_core PRIVATE
    -Wall -Wextra
    "$<$<NOT:$<CONFIG:Debug>>:-ffile-prefix-map=${_rawlab_linux_repo}=/rawlab>"
    "$<$<NOT:$<CONFIG:Debug>>:-ffile-prefix-map=${CMAKE_BINARY_DIR}=/rawlab-build/linux>"
)
target_link_libraries(rawlab_linux_core PUBLIC
    Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick ZLIB::ZLIB rawlab_sony2fuji ${CMAKE_DL_LIBS})

qt_add_executable(rawlab App/main.cpp App/PortalProbe.h)
target_compile_options(rawlab PRIVATE
    -Wall -Wextra
    "$<$<NOT:$<CONFIG:Debug>>:-ffile-prefix-map=${_rawlab_linux_repo}=/rawlab>"
    "$<$<NOT:$<CONFIG:Debug>>:-ffile-prefix-map=${CMAKE_BINARY_DIR}=/rawlab-build/linux>"
)
target_link_libraries(rawlab PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::DBus Qt6::QuickControls2)
qt_add_resources(rawlab rawlab_app_icon PREFIX "/rawlab" BASE "${CMAKE_CURRENT_SOURCE_DIR}/Packaging"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/Packaging/io.raw_lab.RawLab.png")

enable_testing()
qt_add_executable(develop_viewport_tests tests/develop_viewport_tests.cpp)
target_compile_options(develop_viewport_tests PRIVATE -Wall -Wextra)
target_compile_definitions(develop_viewport_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(develop_viewport_tests PRIVATE rawlab_linux_core Qt6::Test)
add_test(NAME develop_viewport_tests COMMAND develop_viewport_tests)

qt_add_executable(workbench_shell_tests tests/workbench_shell_tests.cpp)
target_compile_options(workbench_shell_tests PRIVATE -Wall -Wextra)
target_compile_definitions(workbench_shell_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(workbench_shell_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME workbench_shell_tests COMMAND workbench_shell_tests)

qt_add_executable(darkroom_export_tests tests/darkroom_export_tests.cpp)
target_compile_options(darkroom_export_tests PRIVATE -Wall -Wextra)
target_compile_definitions(darkroom_export_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(darkroom_export_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME darkroom_export_tests COMMAND darkroom_export_tests)

qt_add_executable(master_recipe_v6_tests tests/recipes/master_recipe_v6_tests.cpp)
target_compile_options(master_recipe_v6_tests PRIVATE -Wall -Wextra)
target_compile_definitions(master_recipe_v6_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(master_recipe_v6_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME master_recipe_v6_tests COMMAND master_recipe_v6_tests)

qt_add_executable(look_previews_tests tests/recipes/look_previews_tests.cpp)
target_compile_options(look_previews_tests PRIVATE -Wall -Wextra)
target_compile_definitions(look_previews_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(look_previews_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME look_previews_tests COMMAND look_previews_tests)

qt_add_executable(look_previews_resume_tests tests/recipes/look_previews_resume_tests.cpp)
target_compile_options(look_previews_resume_tests PRIVATE -Wall -Wextra)
target_compile_definitions(look_previews_resume_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(look_previews_resume_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME look_previews_resume_tests COMMAND look_previews_resume_tests)

qt_add_executable(looks_panel_grid_tests tests/recipes/looks_panel_grid_tests.cpp)
target_compile_options(looks_panel_grid_tests PRIVATE -Wall -Wextra)
target_compile_definitions(looks_panel_grid_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(looks_panel_grid_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME looks_panel_grid_tests COMMAND looks_panel_grid_tests)

qt_add_executable(look_browser_tests tests/recipes/look_browser_tests.cpp)
target_compile_options(look_browser_tests PRIVATE -Wall -Wextra)
target_compile_definitions(look_browser_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(look_browser_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME look_browser_tests COMMAND look_browser_tests)

add_executable(style_align_tests tests/ui/style_align_tests.cpp)
target_link_libraries(style_align_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
target_compile_definitions(style_align_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
add_test(NAME style_align_tests COMMAND style_align_tests)

qt_add_executable(parameter_input_tests tests/ui/parameter_input_tests.cpp)
target_compile_options(parameter_input_tests PRIVATE -Wall -Wextra)
target_compile_definitions(parameter_input_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(parameter_input_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME parameter_input_tests COMMAND parameter_input_tests)

qt_add_executable(histogram_item_tests tests/ui/histogram_item_tests.cpp)
target_compile_options(histogram_item_tests PRIVATE -Wall -Wextra)
target_link_libraries(histogram_item_tests PRIVATE rawlab_linux_core Qt6::Test)
add_test(NAME histogram_item_tests COMMAND histogram_item_tests)

qt_add_executable(tone_curve_panel_tests tests/ui/tone_curve_panel_tests.cpp)
target_compile_options(tone_curve_panel_tests PRIVATE -Wall -Wextra)
target_compile_definitions(tone_curve_panel_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(tone_curve_panel_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME tone_curve_panel_tests COMMAND tone_curve_panel_tests)

foreach(test auto_adjust_tests auto_adjust_ui_tests)
    qt_add_executable(${test} tests/auto_adjust/${test}.cpp)
    target_compile_options(${test} PRIVATE -Wall -Wextra)
    target_compile_definitions(${test} PRIVATE
        RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
        RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
    )
    target_link_libraries(${test} PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
    add_test(NAME ${test} COMMAND ${test})
endforeach()

qt_add_executable(workspace_hotreload_tests tests/workspace_hotreload_tests.cpp)
target_compile_options(workspace_hotreload_tests PRIVATE -Wall -Wextra)
target_compile_definitions(workspace_hotreload_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(workspace_hotreload_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME workspace_hotreload_tests COMMAND workspace_hotreload_tests)

qt_add_executable(detail_effects_perf_tests tests/detail_effects_perf_tests.cpp)
target_compile_options(detail_effects_perf_tests PRIVATE -Wall -Wextra)
target_compile_definitions(detail_effects_perf_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(detail_effects_perf_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME detail_effects_perf_tests COMMAND detail_effects_perf_tests)

qt_add_executable(history_curve_color_tests tests/history_curve_color_tests.cpp)
target_compile_options(history_curve_color_tests PRIVATE -Wall -Wextra)
target_compile_definitions(history_curve_color_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(history_curve_color_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME history_curve_color_tests COMMAND history_curve_color_tests)

qt_add_executable(geometry_optics_tests tests/geometry_optics_tests.cpp)
target_compile_options(geometry_optics_tests PRIVATE -Wall -Wextra)
target_compile_definitions(geometry_optics_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(geometry_optics_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME geometry_optics_tests COMMAND geometry_optics_tests)

qt_add_executable(local_masks_spot_heal_tests tests/local_masks_spot_heal_tests.cpp)
target_compile_options(local_masks_spot_heal_tests PRIVATE -Wall -Wextra)
target_compile_definitions(local_masks_spot_heal_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(local_masks_spot_heal_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME local_masks_spot_heal_tests COMMAND local_masks_spot_heal_tests)

qt_add_executable(presets_library_batch_tests tests/presets_library_batch_tests.cpp)
target_compile_options(presets_library_batch_tests PRIVATE -Wall -Wextra)
target_compile_definitions(presets_library_batch_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(presets_library_batch_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME presets_library_batch_tests COMMAND presets_library_batch_tests)

qt_add_executable(color_loupe_tests tests/color_loupe_tests.cpp)
target_compile_options(color_loupe_tests PRIVATE -Wall -Wextra)
target_compile_definitions(color_loupe_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(color_loupe_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME color_loupe_tests COMMAND color_loupe_tests)

qt_add_executable(agent_takeover_tests tests/agent_takeover_tests.cpp)
target_compile_options(agent_takeover_tests PRIVATE -Wall -Wextra)
target_compile_definitions(agent_takeover_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(agent_takeover_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME agent_takeover_tests COMMAND agent_takeover_tests)

qt_add_executable(agent_edit_rules_tests tests/agent/agent_edit_rules_tests.cpp)
target_compile_options(agent_edit_rules_tests PRIVATE -Wall -Wextra)
target_compile_definitions(agent_edit_rules_tests PRIVATE RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(agent_edit_rules_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME agent_edit_rules_tests COMMAND agent_edit_rules_tests)

qt_add_executable(agent_denoise_tests tests/agent/agent_denoise_tests.cpp)
target_compile_options(agent_denoise_tests PRIVATE -Wall -Wextra)
target_compile_definitions(agent_denoise_tests PRIVATE RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(agent_denoise_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME agent_denoise_tests COMMAND agent_denoise_tests)

qt_add_executable(dmabuf_zero_copy_tests tests/dmabuf_zero_copy_tests.cpp)
target_compile_options(dmabuf_zero_copy_tests PRIVATE -Wall -Wextra)
target_compile_definitions(dmabuf_zero_copy_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(dmabuf_zero_copy_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME dmabuf_zero_copy_tests COMMAND dmabuf_zero_copy_tests)

qt_add_executable(ai_model_store_tests tests/ai_model_store_tests.cpp)
target_compile_options(ai_model_store_tests PRIVATE -Wall -Wextra)
target_compile_definitions(ai_model_store_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(ai_model_store_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME ai_model_store_tests COMMAND ai_model_store_tests)

qt_add_executable(ai_denoise_tests tests/ai_denoise_tests.cpp)
target_compile_options(ai_denoise_tests PRIVATE -Wall -Wextra)
target_compile_definitions(ai_denoise_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(ai_denoise_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME ai_denoise_tests COMMAND ai_denoise_tests)

qt_add_executable(ai_ui_tests tests/ai_ui_tests.cpp)
target_compile_options(ai_ui_tests PRIVATE -Wall -Wextra)
target_compile_definitions(ai_ui_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
)
target_link_libraries(ai_ui_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME ai_ui_tests COMMAND ai_ui_tests)

foreach(test subject_mask_models_tests subject_mask_state_tests image_mask_brush_tests subject_mask_ui_tests mask_layers_tests)
    qt_add_executable(${test} tests/subject/${test}.cpp)
    target_compile_options(${test} PRIVATE -Wall -Wextra)
    target_compile_definitions(${test} PRIVATE RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
    target_link_libraries(${test} PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
    add_test(NAME ${test} COMMAND ${test})
endforeach()

foreach(test object_select_scenario_tests object_mask_model_tests object_mask_runner_tests object_mask_controller_tests object_mask_ui_tests object_pan_ui_tests)
    qt_add_executable(${test} tests/object/${test}.cpp)
    target_compile_options(${test} PRIVATE -Wall -Wextra)
    target_compile_definitions(${test} PRIVATE RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
    target_link_libraries(${test} PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
    add_test(NAME ${test} COMMAND ${test})
endforeach()

qt_add_executable(camera_import_store_tests tests/camera_import_store_tests.cpp)
target_compile_options(camera_import_store_tests PRIVATE -Wall -Wextra)
target_link_libraries(camera_import_store_tests PRIVATE rawlab_linux_core Qt6::Test)
add_test(NAME camera_import_store_tests COMMAND camera_import_store_tests)

foreach(test camera_tether_session_tests camera_memory_capture_tests)
    qt_add_executable(${test} tests/${test}.cpp)
    target_compile_options(${test} PRIVATE -Wall -Wextra)
    target_link_libraries(${test} PRIVATE rawlab_linux_core Qt6::Test)
    add_test(NAME ${test} COMMAND ${test})
endforeach()

if(RAWLAB_GPHOTO2_SOURCES MATCHES "GphotoLibrary")
    add_library(fake_gphoto2 MODULE tests/fake_libgphoto2.cpp)
    target_include_directories(fake_gphoto2 PRIVATE "${GPHOTO2_INCLUDE_DIR}")
    target_compile_options(fake_gphoto2 PRIVATE -Wall -Wextra)
    qt_add_executable(gphoto_transport_tests tests/gphoto_transport_tests.cpp)
    target_include_directories(gphoto_transport_tests PRIVATE "${GPHOTO2_INCLUDE_DIR}")
    target_compile_options(gphoto_transport_tests PRIVATE -Wall -Wextra)
    target_compile_definitions(gphoto_transport_tests PRIVATE RAWLAB_FAKE_GPHOTO2="$<TARGET_FILE:fake_gphoto2>")
    target_link_libraries(gphoto_transport_tests PRIVATE rawlab_linux_core Qt6::Test)
    add_dependencies(gphoto_transport_tests fake_gphoto2)
    add_test(NAME gphoto_transport_tests COMMAND gphoto_transport_tests)
endif()

set(RAWLAB_VIRTUAL_CAMERA_PREFIX "" CACHE PATH "libgphoto2 built by scripts/build-virtual-camera.sh; enables virtual_camera_tests and one case in camera_ui_tests")
if(RAWLAB_VIRTUAL_CAMERA_PREFIX)
    qt_add_executable(virtual_camera_tests tests/virtual_camera_tests.cpp)
    target_compile_options(virtual_camera_tests PRIVATE -Wall -Wextra)
    target_compile_definitions(virtual_camera_tests PRIVATE
        RAWLAB_VIRTUAL_GPHOTO2="${RAWLAB_VIRTUAL_CAMERA_PREFIX}/lib/libgphoto2.so.6")
    target_link_libraries(virtual_camera_tests PRIVATE rawlab_linux_core Qt6::Test)
    add_test(NAME virtual_camera_tests COMMAND virtual_camera_tests)
endif()

add_executable(fake_ssh tests/fake_ssh.cpp)
target_compile_options(fake_ssh PRIVATE -Wall -Wextra)
qt_add_executable(sony_wifi_transport_tests tests/sony_wifi_transport_tests.cpp)
target_compile_options(sony_wifi_transport_tests PRIVATE -Wall -Wextra)
target_compile_definitions(sony_wifi_transport_tests PRIVATE RAWLAB_FAKE_SSH="$<TARGET_FILE:fake_ssh>")
target_link_libraries(sony_wifi_transport_tests PRIVATE rawlab_linux_core Qt6::Test)
add_dependencies(sony_wifi_transport_tests fake_ssh)
add_test(NAME sony_wifi_transport_tests COMMAND sony_wifi_transport_tests)

qt_add_executable(photo_switch_tests tests/photo_switch_tests.cpp)
target_compile_options(photo_switch_tests PRIVATE -Wall -Wextra)
target_compile_definitions(photo_switch_tests PRIVATE RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(photo_switch_tests PRIVATE rawlab_linux_core Qt6::Test)
add_test(NAME photo_switch_tests COMMAND photo_switch_tests)

qt_add_executable(hdr_as_sdr_tests tests/hdr_as_sdr_tests.cpp)
target_compile_options(hdr_as_sdr_tests PRIVATE -Wall -Wextra)
target_compile_definitions(hdr_as_sdr_tests PRIVATE RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(hdr_as_sdr_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME hdr_as_sdr_tests COMMAND hdr_as_sdr_tests)

qt_add_executable(photo_marks_tests tests/photo_marks_tests.cpp)
target_compile_options(photo_marks_tests PRIVATE -Wall -Wextra)
target_link_libraries(photo_marks_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_test(NAME photo_marks_tests COMMAND photo_marks_tests)

foreach(test photo_identity_tests photo_identity_services_tests)
    qt_add_executable(${test} tests/identity/${test}.cpp)
    target_compile_options(${test} PRIVATE -Wall -Wextra)
    target_compile_definitions(${test} PRIVATE
        RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
        RAWLAB_LUTOOLS_BUILD_DIR="${RAWLAB_LUTOOLS_BUILD_DIR}"
    )
    target_link_libraries(${test} PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
    add_test(NAME ${test} COMMAND ${test})
endforeach()

add_executable(display_v5_wb_scale_tests tests/color/display_v5_wb_scale_tests.cpp)
target_compile_options(display_v5_wb_scale_tests PRIVATE -Wall -Wextra)
target_include_directories(display_v5_wb_scale_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../lutools/third_party")
target_compile_definitions(display_v5_wb_scale_tests PRIVATE RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
add_test(NAME display_v5_wb_scale_tests COMMAND display_v5_wb_scale_tests)

qt_add_executable(camera_workspace_tests tests/camera_workspace_tests.cpp)
target_compile_options(camera_workspace_tests PRIVATE -Wall -Wextra)
target_link_libraries(camera_workspace_tests PRIVATE rawlab_linux_core Qt6::Test)
add_test(NAME camera_workspace_tests COMMAND camera_workspace_tests)

foreach(test camera_ui_tests camera_ui_states_tests)
    qt_add_executable(${test} tests/${test}.cpp tests/camera_ui_harness.h)
    target_compile_options(${test} PRIVATE -Wall -Wextra)
    target_compile_definitions(${test} PRIVATE
        RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
        RAWLAB_FAKE_SSH="$<TARGET_FILE:fake_ssh>"
    )
    target_link_libraries(${test} PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
    add_dependencies(${test} fake_ssh)
    add_test(NAME ${test} COMMAND ${test})
endforeach()
if(RAWLAB_VIRTUAL_CAMERA_PREFIX)
    target_compile_definitions(camera_ui_tests PRIVATE
        RAWLAB_VIRTUAL_GPHOTO2="${RAWLAB_VIRTUAL_CAMERA_PREFIX}/lib/libgphoto2.so.6")
endif()

qt_add_executable(portal_probe_tests tests/startup/portal_probe_tests.cpp)
target_compile_options(portal_probe_tests PRIVATE -Wall -Wextra)
target_include_directories(portal_probe_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(portal_probe_tests PRIVATE Qt6::DBus Qt6::Test)
add_test(NAME portal_probe_tests COMMAND portal_probe_tests)

add_library(slow_dns MODULE tests/startup/slow_dns.cpp)
target_compile_options(slow_dns PRIVATE -Wall -Wextra)
target_link_libraries(slow_dns PRIVATE Qt6::Core)
qt_add_executable(update_tests tests/startup/update_tests.cpp)
target_compile_options(update_tests PRIVATE -Wall -Wextra)
target_compile_definitions(update_tests PRIVATE
    RAWLAB_SOURCE_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/.."
    RAWLAB_APP="$<TARGET_FILE:rawlab>"
    RAWLAB_SLOW_DNS="$<TARGET_FILE:slow_dns>"
)
target_link_libraries(update_tests PRIVATE rawlab_linux_core rawlab_linux_coreplugin Qt6::QuickControls2 Qt6::Test)
add_dependencies(update_tests rawlab slow_dns)
add_test(NAME update_tests COMMAND update_tests)

# 用真实 sshd 核对系统 ssh 客户端的行为，没装 openssh-server 的机器上不注册。
find_program(RAWLAB_SSHD sshd PATHS /usr/sbin)
if(RAWLAB_SSHD)
    qt_add_executable(sony_ssh_client_tests tests/sony_ssh_client_tests.cpp)
    target_compile_options(sony_ssh_client_tests PRIVATE -Wall -Wextra)
    add_library(fake_shadow MODULE tests/fake_shadow.cpp)
    target_compile_options(fake_shadow PRIVATE -Wall -Wextra)
    target_compile_definitions(sony_ssh_client_tests PRIVATE
        RAWLAB_SSHD="${RAWLAB_SSHD}"
        RAWLAB_FAKE_SHADOW="$<TARGET_FILE:fake_shadow>"
    )
    add_dependencies(sony_ssh_client_tests fake_shadow)
    target_link_libraries(sony_ssh_client_tests PRIVATE rawlab_linux_core Qt6::Network Qt6::Test crypt)
    add_test(NAME sony_ssh_client_tests COMMAND sony_ssh_client_tests)
else()
    message(WARNING "sshd not found: sony_ssh_client_tests is NOT built, so nothing checks the real ssh client. Install openssh-server and configure again to run it.")
endif()
