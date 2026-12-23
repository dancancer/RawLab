#pragma once

#include <array>
#include <string_view>

namespace rawlab {

struct DesktopChromeStringEntry {
    std::string_view zh;
    std::array<std::string_view, 6> text;
};

// Order matches rawlab::generated::Locale: ZhHans, En, De, Fr, Ja, Es.
inline constexpr std::array<DesktopChromeStringEntry, 72> kDesktopChromeFallback = {{
    {"文件", {"文件", "File", "Datei", "Fichier", "ファイル", "Archivo"}},
    {"查看", {"查看", "View", "Ansicht", "Affichage", "表示", "Ver"}},
    {"工具", {"工具", "Tools", "Werkzeuge", "Outils", "ツール", "Herramientas"}},
    {"帮助", {"帮助", "Help", "Hilfe", "Aide", "ヘルプ", "Ayuda"}},
    {"退出", {"退出", "Quit", "Beenden", "Quitter", "終了", "Salir"}},
    {"就绪", {"就绪", "Ready", "Bereit", "Prêt", "準備完了", "Listo"}},
    {"色调曲线", {"色调曲线", "Tone Curve", "Tonwertkurve", "Courbe des tonalités", "トーンカーブ", "Curva tonal"}},
    {"白色色阶", {"白色色阶", "Whites", "Weiß", "Blancs", "白レベル", "Blancos"}},
    {"黑色色阶", {"黑色色阶", "Blacks", "Schwarz", "Noirs", "黒レベル", "Negros"}},
    {"自然饱和度", {"自然饱和度", "Vibrance", "Dynamik", "Vibrance", "自然な彩度", "Intensidad"}},
    {"内置外观", {"内置外观", "Bundled Looks", "Integrierte Looks", "Rendus intégrés", "内蔵ルック", "Aspectos integrados"}},
    {"拍摄时", {"拍摄时", "As Shot", "Wie Aufnahme", "Tel quel", "撮影時", "Como se tomó"}},
    {"照片处理", {"照片处理", "Processing", "Verarbeitung", "Traitement", "現像処理", "Procesamiento"}},
    {"处理版本", {"处理版本", "Process Version", "Prozessversion", "Version de traitement", "処理バージョン", "Versión de proceso"}},
    {"曝光基准", {"曝光基准", "Exposure Mode", "Belichtungsmodus", "Mode d'exposition", "露出基準", "Modo de exposición"}},
    {"RAW 细节", {"RAW 细节", "RAW Detail", "RAW-Detail", "Détail RAW", "RAW ディテール", "Detalle RAW"}},
    {"X3F 模式", {"X3F 模式", "X3F Mode", "X3F-Modus", "Mode X3F", "X3F モード", "Modo X3F"}},
    {"传统", {"传统", "Legacy", "Klassisch", "Hérité", "従来", "Heredado"}},
    {"导出照片", {"导出照片", "Export Photo", "Foto exportieren", "Exporter la photo", "写真を書き出す", "Exportar foto"}},
    {"格式", {"格式", "Format", "Format", "Format", "形式", "Formato"}},
    {"照片质量", {"照片质量", "Quality", "Qualität", "Qualité", "画質", "Calidad"}},
    {"预计大小", {"预计大小", "Estimated Size", "Geschätzte Größe", "Taille estimée", "推定サイズ", "Tamaño estimado"}},
    {"尺寸", {"尺寸", "Dimensions", "Abmessungen", "Dimensions", "サイズ", "Dimensiones"}},
    {"限制长边", {"限制长边", "Limit Long Edge", "Lange Kante begrenzen", "Limiter le bord long", "長辺を制限", "Limitar lado largo"}},
    {"位置与隐私", {"位置与隐私", "Metadata Privacy", "Metadaten-Datenschutz", "Confidentialité", "メタデータ保護", "Privacidad de metadatos"}},
    {"包含拍摄地点", {"包含拍摄地点", "Include Location (GPS)", "Standort (GPS) einschließen", "Inclure la position (GPS)", "位置情報 (GPS) を含める", "Incluir ubicación (GPS)"}},
    {"包含序列号", {"包含序列号", "Include Serial Numbers", "Seriennummern einschließen", "Inclure les numéros de série", "シリアル番号を含める", "Incluir números de serie"}},
    {"输出路径", {"输出路径", "Destination", "Zielpfad", "Destination", "出力先", "Destino"}},
    {"浏览", {"浏览", "Browse", "Durchsuchen", "Parcourir", "参照", "Examinar"}},
    {"关闭", {"关闭", "Close", "Schließen", "Fermer", "閉じる", "Cerrar"}},
    {"内置 LUT 资源未就绪", {"内置 LUT 资源未就绪", "Bundled LUT assets unavailable", "LUT-Dateien nicht verfügbar", "Fichiers LUT indisponibles", "内蔵 LUT が未配置です", "Archivos LUT no disponibles"}},
    {"相纸印相", {"相纸印相", "Optical Print", "Papierabzug", "Tirage papier", "光学プリント", "Copia en papel"}},
    {"底片扫描", {"底片扫描", "Negative Scan", "Negativscan", "Scan négatif", "ネガスキャン", "Escaneo de negativo"}},
    {"光晕", {"光晕", "Halation", "Lichthof", "Halo", "ハレーション", "Halación"}},
    {"胶片颗粒", {"胶片颗粒", "Film Grain", "Filmkorn", "Grain argentique", "フィルム粒子", "Grano de película"}},
    {"自动白平衡", {"自动白平衡", "Auto WB", "Auto-WB", "Balance auto", "オート WB", "Balance automático"}},
    {"导出完成", {"导出完成", "Exported", "Exportiert", "Exporté", "書き出し完了", "Exportado"}},
    {"移除目录", {"移除目录", "Remove Folder", "Ordner entfernen", "Retirer le dossier", "フォルダを削除", "Quitar carpeta"}},
    {"检测到外部编辑更新", {"检测到外部编辑更新", "External edit update detected", "Externe Bearbeitung erkannt", "Modification externe détectée", "外部での編集更新を検出しました", "Actualización de edición externa detectada"}},
    {"加载外部修改", {"加载外部修改", "Load External Edit", "Externe Änderung laden", "Charger la modification", "外部変更を読み込む", "Cargar cambio externo"}},
    {"保留当前草稿", {"保留当前草稿", "Keep Local Draft", "Entwurf behalten", "Conserver le brouillon", "ローカル下書きを保持", "Conservar borrador"}},
    {"已同步外部编辑", {"已同步外部编辑", "Synced external edit", "Externe Bearbeitung synchronisiert", "Modification externe synchronisée", "外部編集を同期しました", "Edición externa sincronizada"}},
    {"EXIF + 图像分析", {"EXIF + 图像分析", "EXIF + Image Analysis", "EXIF + Bildanalyse", "EXIF + analyse d'image", "EXIF + 画像解析", "EXIF + análisis de imagen"}},
    {"EXIF 光学模型", {"EXIF 光学模型", "EXIF Optical Model", "EXIF-Optikmodell", "Modèle optique EXIF", "EXIF 光学モデル", "Modelo óptico EXIF"}},
    {"图像分析", {"图像分析", "Image Analysis", "Bildanalyse", "Analyse d'image", "画像解析", "Análisis de imagen"}},
    {"默认回退", {"默认回退", "Default Fallback", "Standard-Fallback", "Repli par défaut", "既定フォールバック", "Respaldo predeterminado"}},
    {"切换到处理 v4", {"切换到处理 v4", "Switch to Process v4", "Zu Prozess v4 wechseln", "Passer au traitement v4", "処理 v4 に切替", "Cambiar a proceso v4"}},
    {"捕获锐化需要处理版本 v4", {"捕获锐化需要处理版本 v4", "Capture Sharpening requires Process v4", "Aufnahmeschärfen erfordert Prozess v4", "La netteté de capture nécessite le traitement v4", "キャプチャシャープには処理 v4 が必要です", "La nitidez de captura requiere proceso v4"}},
    {"建议在 1:1 视图下观察捕获锐化细节", {"建议在 1:1 视图下观察捕获锐化细节", "Inspect Capture Sharpening at 1:1 zoom", "Aufnahmeschärfen bei 1:1-Zoom prüfen", "Vérifiez la netteté de capture à 1:1", "1:1 表示でキャプチャシャープの詳細を確認してください", "Inspeccione la nitidez de captura al 1:1"}},
    {"放大至 1:1", {"放大至 1:1", "Zoom to 1:1", "Auf 1:1 zoomen", "Zoom 1:1", "1:1 に拡大", "Zoom 1:1"}},
    {"在去马赛克阶段补偿传感器光学低通与衍射模糊", {"在去马赛克阶段补偿传感器光学低通与衍射模糊", "Compensates optical low-pass and diffraction blur at demosaic", "Kompensiert Tiefpass- und Beugungsunschärfe beim Demosaicing", "Compense le flou optique et la diffraction au dématriçage", "デモザイク段階で光学ローパスと回折ボケを補正します", "Compensa el desenfoque óptico y la difracción al demosaicar"}},
    {"在“细节”面板精细调整", {"在“细节”面板精细调整", "Fine-tune in the Detail panel", "Im Detail-Panel feinabstimmen", "Affiner dans le panneau Détail", "「ディテール」パネルで微調整", "Ajustar en el panel Detalle"}},
    {"前往细节", {"前往细节", "Open Detail", "Zu Details", "Ouvrir Détail", "ディテールへ", "Ir a Detalle"}},
    {"创意锐化", {"创意锐化", "Creative Sharpening", "Kreatives Schärfen", "Netteté créative", "クリエイティブシャープ", "Enfoque creativo"}},
    {"自动噪点保护", {"自动噪点保护", "Auto Noise Protection", "Automatischer Rauschschutz", "Protection auto du bruit", "自動ノイズ保護", "Protección automática de ruido"}},
    {"噪点阈值", {"噪点阈值", "Noise Threshold", "Rauschschwelle", "Seuil de bruit", "ノイズしきい値", "Umbral de ruido"}},
    {"抗振铃保护", {"抗振铃保护", "Anti-Ringing", "Anti-Ringing-Schutz", "Anti-artefacts", "リンギング低減", "Antirresonancia"}},
    {"边角增强", {"边角增强", "Corner Boost", "Eckenverstärkung", "Renforcement des coins", "周辺強調", "Refuerzo de esquinas"}},
    {"新 RAW 默认行为", {"新 RAW 默认行为", "New RAW Default", "Standard für neue RAWs", "Défaut nouveaux RAW", "新規 RAW の既定動作", "Predeterminado para RAW"}},
    {"白色：锐化区域 · 黑色：噪点保护 · 红色：高光裁剪保护", {"白色：锐化区域 · 黑色：噪点保护 · 红色：高光裁剪保护", "White: sharpened · Black: noise protected · Red: highlight protected", "Weiß: geschärft · Schwarz: Rauschschutz · Rot: Lichterschutz", "Blanc : netteté · Noir : bruit protégé · Rouge : hautes lumières", "白：シャープ適用 · 黒：ノイズ保護 · 赤：ハイライト保護", "Blanco: enfoque · Negro: ruido protegido · Rojo: altas luces"}},
    {"蒙版预览", {"蒙版预览", "Mask Preview", "Maskenvorschau", "Aperçu du masque", "マスクプレビュー", "Vista de máscara"}},
    {"氛围", {"氛围", "Atmosphere", "Atmosphäre", "Atmosphère", "雰囲気", "Atmósfera"}},
    {"辉光", {"辉光", "Bloom", "Überstrahlung", "Lueur", "ブルーム", "Resplandor"}},
    {"辉光强度", {"辉光强度", "Bloom Amount", "Überstrahlungsstärke", "Intensité de lueur", "ブルーム強度", "Intensidad de resplandor"}},
    {"辉光阈值", {"辉光阈值", "Bloom Threshold", "Überstrahlungsschwelle", "Seuil de lueur", "ブルームしきい値", "Umbral de resplandor"}},
    {"辉光半径", {"辉光半径", "Bloom Radius", "Überstrahlungsradius", "Rayon de lueur", "ブルーム半径", "Radio de resplandor"}},
    {"重置锐化", {"重置锐化", "Reset Sharpening", "Schärfen zurücksetzen", "Réinitialiser la netteté", "シャープをリセット", "Restablecer enfoque"}},
    {"重置氛围", {"重置氛围", "Reset Atmosphere", "Atmosphäre zurücksetzen", "Réinitialiser l'atmosphère", "雰囲気をリセット", "Restablecer atmósfera"}},
    {"重置暗角", {"重置暗角", "Reset Vignette", "Vignette zurücksetzen", "Réinitialiser le vignettage", "周辺減光をリセット", "Restablecer viñeta"}},
    {"重置颗粒", {"重置颗粒", "Reset Grain", "Korn zurücksetzen", "Réinitialiser le grain", "粒子をリセット", "Restablecer grano"}},
    {"重置光晕", {"重置光晕", "Reset Halation", "Lichthof zurücksetzen", "Réinitialiser le halo", "ハレーションをリセット", "Restablecer halación"}},
    {"重置辉光", {"重置辉光", "Reset Bloom", "Überstrahlung zurücksetzen", "Réinitialiser la lueur", "ブルームをリセット", "Restablecer resplandor"}},
}};

}  // namespace rawlab
