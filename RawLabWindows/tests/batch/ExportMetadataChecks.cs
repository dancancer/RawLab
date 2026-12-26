using System.Buffers.Binary;
using System.IO;
using System.Text.Json;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using RawLab.Windows;

internal static class ExportMetadataChecks
{
    internal static JsonElement Read(string path) => JsonDocument.Parse(ExportMetadata.Run(
        ["-j", "-n", "-EXIF:all", "-GPS:all", "-XMP:all", path])).RootElement[0].Clone();

    private static void Encode(string path, bool png)
    {
        var pixels=Enumerable.Range(0,36).Select(i=>(byte)(i*7)).ToArray();
        var bitmap=BitmapSource.Create(3,2,96,96,PixelFormats.Rgb48,null,pixels,18);
        BitmapEncoder encoder=png ? new PngBitmapEncoder() : new JpegBitmapEncoder();
        encoder.Frames.Add(BitmapFrame.Create(bitmap));
        using var stream=File.Create(path); encoder.Save(stream);
    }

    private static byte[] ImageData(string path)
    {
        var bytes=File.ReadAllBytes(path);
        if (Path.GetExtension(path)==".png")
        {
            using var data=new MemoryStream();
            for (int offset=8;offset<bytes.Length;)
            {
                var length=checked((int)BinaryPrimitives.ReadUInt32BigEndian(bytes.AsSpan(offset,4)));
                if (bytes.AsSpan(offset+4,4).SequenceEqual("IDAT"u8)) data.Write(bytes,offset+8,length);
                offset+=length+12;
            }
            return data.ToArray();
        }
        for (int offset=2;offset<bytes.Length;)
        {
            if (bytes[offset]!=0xff) throw new InvalidDataException("Invalid JPEG segment");
            if (bytes[offset+1]==0xda) return bytes[offset..];
            offset+=2+BinaryPrimitives.ReadUInt16BigEndian(bytes.AsSpan(offset+2,2));
        }
        throw new InvalidDataException("Missing JPEG scan");
    }

    internal static void Run(string output, Action<bool,string> check)
    {
        var directory=Path.Combine(output,"EXIF 中文 & 路径"); Directory.CreateDirectory(directory);
        var source=Path.Combine(directory,"原图.jpg"); Encode(source,false);
        ExportMetadata.Run(["-overwrite_original", "-Make=Fixture Camera", "-Model=Fixture Model",
            "-LensModel=Fixture 50mm", "-DateTimeOriginal=2021:03:04 05:06:07", "-ExposureTime=1/125",
            "-FNumber=2.8", "-ISO=400", "-GPSLatitude=31.2", "-GPSLatitudeRef=N",
            "-GPSLongitude=121.5", "-GPSLongitudeRef=E",
            "-ExifIFD:SerialNumber=BODY-SN-123", "-ExifIFD:LensSerialNumber=LENS-SN-456",
            "-ExifIFD:OwnerName=Fixture Owner",
            "-XMP-aux:SerialNumber=AUX-SN-123", "-XMP-aux:LensSerialNumber=AUX-LENS-456",
            "-XMP-exifEX:BodySerialNumber=BODY-SN-123", "-XMP-exifEX:LensSerialNumber=LENS-SN-456",
            "-XMP-exifEX:CameraOwnerName=Fixture Owner",
            "-Orientation#=6",
            "-ExifImageWidth=999", "-ExifImageHeight=777", "-ColorSpace#=65535",
            "-ThumbnailImage<="+source, source]);
        var original=File.ReadAllBytes(source);
        foreach (var png in new[]{false,true})
        {
            var path=Path.Combine(directory,png ? "导出.png" : "导出.jpg"); Encode(path,png);
            var before=ImageData(path); ExportMetadata.Preserve(source,path); var tags=Read(path);
            check(tags.GetProperty("Make").GetString()=="Fixture Camera" &&
                tags.GetProperty("LensModel").GetString()=="Fixture 50mm" &&
                tags.GetProperty("DateTimeOriginal").GetString()=="2021:03:04 05:06:07",
                $"{Path.GetExtension(path)} retains camera, lens and capture date on Unicode paths");
            check(tags.GetProperty("ISO").GetInt32()==400 &&
                Math.Abs(tags.GetProperty("ExposureTime").GetDouble()-.008)<1e-8 &&
                Math.Abs(tags.GetProperty("FNumber").GetDouble()-2.8)<1e-6,
                "Exposure, aperture and ISO survive export");
            check(!tags.TryGetProperty("GPSLatitude",out _) &&
                !tags.TryGetProperty("GPSLongitude",out _) &&
                !tags.TryGetProperty("BodySerialNumber",out _) &&
                !tags.TryGetProperty("LensSerialNumber",out _) &&
                !tags.TryGetProperty("CameraOwnerName",out _) &&
                !tags.TryGetProperty("OwnerName",out _) &&
                !tags.TryGetProperty("SerialNumber",out _),
                $"{Path.GetExtension(path)} strips GPS and serial/owner tags by default");
            check(tags.GetProperty("Orientation").GetInt32()==1 &&
                tags.GetProperty("ExifImageWidth").GetInt32()==3 &&
                tags.GetProperty("ExifImageHeight").GetInt32()==2 &&
                tags.GetProperty("ColorSpace").GetInt32()==1,
                "Orientation, dimensions and sRGB describe developed pixels");
            check(!tags.TryGetProperty("ThumbnailImage",out _) && !tags.TryGetProperty("MakerNote",out _),
                "RAW thumbnails and opaque MakerNotes are excluded");
            check(before.SequenceEqual(ImageData(path)),"Metadata copy preserves compressed image data exactly");
            if (png) check(File.ReadAllBytes(path)[24]==16 &&
                File.ReadAllBytes(path).AsSpan().IndexOf("eXIf"u8)>=0,"16-bit PNG contains a standard eXIf chunk");
        }
        foreach (var (incLoc, incSer) in new[] { (true, false), (false, true), (true, true) })
        {
            var optPath = Path.Combine(directory, $"opt-{incLoc}-{incSer}.jpg");
            Encode(optPath, false);
            ExportMetadata.Preserve(source, optPath, includeLocation: incLoc, includeSerialNumbers: incSer);
            var optTags = Read(optPath);
            var hasGps = optTags.TryGetProperty("GPSLatitude", out var gpsLat) && Math.Abs(gpsLat.GetDouble() - 31.2) < 1e-6;
            var hasSerial =
                ((optTags.TryGetProperty("SerialNumber", out var exifSn) && exifSn.GetString() == "BODY-SN-123") ||
                 (optTags.TryGetProperty("BodySerialNumber", out var bodySn) && bodySn.GetString() == "BODY-SN-123")) &&
                optTags.TryGetProperty("LensSerialNumber", out var lensSn) && lensSn.GetString() == "LENS-SN-456" &&
                ((optTags.TryGetProperty("OwnerName", out var ownerName) && ownerName.GetString() == "Fixture Owner") ||
                 (optTags.TryGetProperty("CameraOwnerName", out var owner) && owner.GetString() == "Fixture Owner"));
            check(hasGps == incLoc && hasSerial == incSer,
                $"Privacy combination ({incLoc}, {incSer}) enforces GPS and serials independently");
        }
        var p3Path = Path.Combine(directory, "导出-P3.jpg");
        Encode(p3Path, false);
        ExportMetadata.Preserve(source, p3Path, ExportColorSpace.DisplayP3);
        var p3Tags = Read(p3Path);
        check(p3Tags.GetProperty("ColorSpace").GetInt32() == 65535,
            "Wide-gamut export writes EXIF ColorSpace=65535 instead of sRGB");
        var missingTiff = Path.Combine(directory, "跳过-16bit.tif");
        ExportMetadata.Preserve(source, missingTiff, ExportColorSpace.AdobeRgb);
        check(!File.Exists(missingTiff),
            "TIFF targets skip WIC/ExifTool metadata rewrite completely");
        var plain=Path.Combine(directory,"无拍摄信息.png"); Encode(plain,true);
        var emptyOutput=Path.Combine(directory,"空元数据.jpg"); Encode(emptyOutput,false);
        ExportMetadata.Preserve(plain,emptyOutput);
        check(!Read(emptyOutput).TryGetProperty("Make",out _),"Input without shooting EXIF can still export");
        try { ExportMetadata.Preserve(source,source); throw new Exception("Source overwrite accepted"); }
        catch (InvalidOperationException) { check(true,"EXIF source overwrite rejected"); }
        check(original.SequenceEqual(File.ReadAllBytes(source)),"Metadata source remains byte-identical");

        RunNonAcpInstallAndPhotoChecks(output, source, check);
    }

    private static void CopyDirectory(string sourceDir, string destDir)
    {
        Directory.CreateDirectory(destDir);
        foreach (var file in Directory.GetFiles(sourceDir))
            File.Copy(file, Path.Combine(destDir, Path.GetFileName(file)), overwrite: true);
        foreach (var subDir in Directory.GetDirectories(sourceDir))
            CopyDirectory(subDir, Path.Combine(destDir, Path.GetFileName(subDir)));
    }

    // 靠磁盘的 8.3 短文件名绕开代码页；关掉短文件名的磁盘上，这种安装目录目前仍不能写元数据。
    private static void RunNonAcpInstallAndPhotoChecks(string output, string templateSource, Action<bool, string> check)
    {
        var bundledExifTool = Path.Combine(AppContext.BaseDirectory, "ExifTool");
        var unicodeInstallRoot = Path.Combine(output, "Install_2026年10月_名1_한글📷");
        var unicodePhotoDir = Path.Combine(output, "Photos_2026年10月_名1_한글📷");
        CopyDirectory(bundledExifTool, Path.Combine(unicodeInstallRoot, "ExifTool"));
        Directory.CreateDirectory(unicodePhotoDir);

        var unicodeSource = Path.Combine(unicodePhotoDir, "原图_2026年10月_名1_한글📷.jpg");
        File.Copy(templateSource, unicodeSource, overwrite: true);

        ExifToolSession.RetireForTests();
        ExifToolSession.BaseDirectoryForTests = unicodeInstallRoot;
        try
        {
            var resolved = ExportMetadata.VerifyAvailable();
            check(resolved.StartsWith(unicodeInstallRoot, StringComparison.OrdinalIgnoreCase),
                "VerifyAvailable resolves ExifTool under a non-ACP install directory");

            // Read and write both JPEG and PNG via -stay_open session across non-ACP install & photo paths.
            var srcTags = Read(unicodeSource);
            var sessionPid = ExifToolSession.ActiveProcessIdForTests;
            check(sessionPid is > 0 && srcTags.GetProperty("Make").GetString() == "Fixture Camera",
                "stay_open reads EXIF from a non-ACP photo path when installed in a non-ACP directory");

            foreach (var png in new[] { false, true })
            {
                var dest = Path.Combine(unicodePhotoDir, png ? "导出_2026年10月_名1_한글📷.png" : "导出_2026年10月_名1_한글📷.jpg");
                Encode(dest, png);
                ExportMetadata.Preserve(unicodeSource, dest);
                var tags = Read(dest);
                check(ExifToolSession.ActiveProcessIdForTests == sessionPid &&
                    tags.GetProperty("Make").GetString() == "Fixture Camera" &&
                    tags.GetProperty("LensModel").GetString() == "Fixture 50mm" &&
                    tags.GetProperty("ISO").GetInt32() == 400,
                    $"stay_open reuses one perl.exe process to preserve {Path.GetExtension(dest)} EXIF across non-ACP paths");
            }

            // Retire (cancel/close) the stay_open process and verify it exits cleanly and restarts on the next call.
            ExifToolSession.RetireForTests();
            check(ExifToolSession.ActiveProcessIdForTests is null,
                "Retire closes the stay_open perl.exe session cleanly");
            var afterRetire = Read(unicodeSource);
            var restartedPid = ExifToolSession.ActiveProcessIdForTests;
            check(restartedPid is > 0 && restartedPid != sessionPid &&
                afterRetire.GetProperty("Make").GetString() == "Fixture Camera",
                "stay_open restarts a fresh perl.exe process after Retire in a non-ACP install directory");

            // Prove time-limit enforcement kills real perl.exe cleanly and recovers on the next command.
            var timeoutDest = Path.Combine(unicodePhotoDir, "超时_2026年10月_名1_한글📷.jpg");
            Encode(timeoutDest, false);
            var timedOut = false;
            ExifToolSession.CommandTimeoutMilliseconds = 1;
            try { ExportMetadata.Preserve(unicodeSource, timeoutDest); }
            catch (IOException ex) { timedOut = ex.Message == Loc.Text("写入 EXIF 超时，未保存导出结果。"); }
            finally { ExifToolSession.CommandTimeoutMilliseconds = 60_000; }
            check(timedOut && ExifToolSession.ActiveProcessIdForTests is null,
                "Command timeout retires real perl.exe in a non-ACP install directory");
            var afterTimeout = Read(unicodeSource);
            var recoveredPid = ExifToolSession.ActiveProcessIdForTests;
            check(recoveredPid is > 0 && recoveredPid != restartedPid &&
                afterTimeout.GetProperty("Make").GetString() == "Fixture Camera",
                "Real perl.exe session recovers with a fresh process after timeout");

            // Prove single-shot fallback also works with real perl.exe under non-ACP install & photo paths.
            ExifToolSession.RetireForTests();
            var forcedSingleShot = false;
            ExifToolSession.LauncherForTests = start =>
            {
                if (start.ArgumentList.Contains("-stay_open"))
                {
                    forcedSingleShot = true;
                    throw new IOException("force single-shot fallback");
                }
                return System.Diagnostics.Process.Start(start);
            };
            try
            {
                var singleShotDest = Path.Combine(unicodePhotoDir, "单次_2026年10月_名1_한글📷.jpg");
                Encode(singleShotDest, false);
                ExportMetadata.Preserve(unicodeSource, singleShotDest);
                var ssTags = Read(singleShotDest);
                check(forcedSingleShot && ssTags.GetProperty("Make").GetString() == "Fixture Camera",
                    "Single-shot fallback writes and reads JPEG EXIF when both install and photo paths are non-ACP");
            }
            finally
            {
                ExifToolSession.LauncherForTests = null;
            }
        }
        finally
        {
            ExifToolSession.RetireForTests();
            ExifToolSession.BaseDirectoryForTests = null;
        }
    }
}
