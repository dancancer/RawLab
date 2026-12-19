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

    // Compare encoded image data, independently of the metadata reader.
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
    }
}
