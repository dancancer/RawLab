using System.Diagnostics;
using System.IO;
using System.Security.Cryptography;
using System.Text.Json;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using RawLab.Windows;

internal static class RasterChecks
{
    internal static void Run(string repo,string raw,string cli,Action<bool,string> check)
    {
        FirstPreviewChecks.Run([],check);
        foreach(var name in new[]{"image.JPG","image.jpeg","image.PNG","image.tif","image.TIFF"})
            check(LibraryEntry.IsRaster(name) && LibraryEntry.IsImage(name) && !LibraryEntry.IsRaw(name),"Ordinary image classification: "+name);
        check(LibraryEntry.IsImage("image.ARW") && !LibraryEntry.IsImage("image.txt"),"RAW classification is retained without admitting arbitrary files");
        check(LibraryEntry.IsRaw("sigma.X3F") && LibraryEntry.IsImage("sigma.X3F") &&
            LibraryEntry.ImageFilter.Contains("*.x3f",StringComparison.Ordinal),"Sigma X3F is admitted as RAW by the photo picker");
        var output=Path.Combine(repo,"build","windows-raster",DateTime.UtcNow.ToString("yyyyMMdd-HHmmss")+"-"+Guid.NewGuid().ToString("N")[..8]);
        var inputs=Path.Combine(output,"inputs");Directory.CreateDirectory(inputs);
        const int width=48,height=32;
        var pixels=new byte[width*height*3];
        for(var y=0;y<height;y++)for(var x=0;x<width;x++)
        {var p=(y*width+x)*3;pixels[p]=(byte)(32+x*3);pixels[p+1]=(byte)(25+y*5);pixels[p+2]=(byte)(21+x*2+y);}
        var bitmap=BitmapSource.Create(width,height,96,96,PixelFormats.Rgb24,null,pixels,width*3);bitmap.Freeze();
        var png=Path.Combine(inputs,"pattern.png");var jpeg=Path.Combine(inputs,"ordinary.jpg");var tiff=Path.Combine(inputs,"classic.tiff");
        Save(png,new PngBitmapEncoder());Save(jpeg,new JpegBitmapEncoder{QualityLevel=96});
        Save(tiff,new TiffBitmapEncoder{Compression=TiffCompressOption.None});
        var extlessDng=Path.Combine(inputs,"10009876");
        var dngFixture=Path.Combine(repo,"lutools","tests","fixtures","linear-uncompressed.dng");
        if(File.Exists(dngFixture))
        {
            File.Copy(dngFixture,extlessDng,true);
            check(LibraryEntry.IsImage(extlessDng) && PhotoInput.IsRaw(extlessDng) && !PhotoInput.IsRaster(extlessDng),
                "Extensionless DNG is accepted as RAW via core file_detect");
        }
        var jpegNamedDng=Path.Combine(inputs,"transcoded.DNG");
        File.Copy(jpeg,jpegNamedDng,true);
        check(LibraryEntry.IsImage(jpegNamedDng) && PhotoInput.IsRaster(jpegNamedDng) && !PhotoInput.IsRaw(jpegNamedDng) && PhotoInput.IsHDRContainer(jpegNamedDng),
            "JPEG named .DNG is classified as raster JPEG via core file_detect");
        var plainTextNoExt=Path.Combine(inputs,"README");
        File.WriteAllText(plainTextNoExt,"not a photo");
        check(!LibraryEntry.IsImage(plainTextNoExt) && !PhotoInput.IsRaw(plainTextNoExt) && !PhotoInput.IsRaster(plainTextNoExt),
            "Extensionless plain text file is rejected by LibraryEntry.IsImage");
        var metadataProtected=false;
        try { ExportMetadata.Preserve(png,png); }
        catch(InvalidOperationException error) when(error.Message==Loc.Text("不能覆盖原始文件。")) { metadataProtected=true; }
        check(metadataProtected,"Raster metadata writer reports the dedicated original-file protection message");
        var identities=new[]{raw,png,jpeg,tiff}.ToDictionary(path=>path,Hash);
        using var engine=new RenderEngine(0);
        var suppliedRaster=Environment.GetEnvironmentVariable("RAWLAB_TEST_RASTER");
        if(!string.IsNullOrEmpty(suppliedRaster))
        {
            foreach(var source in new[]{raw,suppliedRaster})
            {
                var input=Path.Combine(inputs,"用户样片"+Path.GetExtension(source));File.Copy(source,input,true);
                var before=Hash(input);
                var suppliedPreview=engine.RenderPreview(input,new(),null,512,false,false,false).Result.Image;
                check(suppliedPreview.PixelWidth==512 && suppliedPreview.PixelHeight is >=341 and <=342,
                    "Supplied original photo previews on a Unicode path: "+Path.GetExtension(input));
                var gui=Path.Combine(output,Path.GetExtension(input).TrimStart('.')+"-supplied-gui.png");
                var agent=Path.Combine(output,Path.GetExtension(input).TrimStart('.')+"-supplied-agent.png");
                var suppliedRecipe=agent+".json";
                engine.Render(input,new(),null,0,output:gui,longEdge:512);
                File.WriteAllText(suppliedRecipe,engine.AgentRecipe(input,new(),null,agent,512));RunCli(suppliedRecipe);Compare(gui,agent);
                check(before.SequenceEqual(Hash(input)),"Supplied original photo remains byte-for-byte unchanged");
            }
        }
        using(var forced=new RenderEngine(2))
        {
            var forcedDefaultOk=false;
            var forcedDefaultUnsupported=false;
            try
            {
                var forcedResult=forced.Render(png,new(),null,32,statistics:false,clipping:false)!;
                check(forcedResult.Backend==3,"Direct Force GPU on raster succeeds only on real D3D11 hardware backend");
                forcedDefaultOk=true;
            }
            catch(InvalidOperationException error) when(error.Message==Loc.Text("当前照片、外观或处理方式不支持强制 GPU，可切换为自动（Auto）回退。"))
            {
                forcedDefaultUnsupported=true;
            }
            check(forcedDefaultOk || forcedDefaultUnsupported,"Direct Force GPU on raster either executes on D3D11 hardware or reports Force GPU unsupported when no adapter is available");

            var geomSettings=new Adjustments{Geometry=new(0,0,1,1,0,false,false,3.0,0,0)};
            if(forcedDefaultOk)
            {
                var forcedGeom=forced.Render(png,geomSettings,null,32,statistics:false,clipping:false)!;
                check(forcedGeom.Backend==3,"Direct Force GPU on raster with active geometry executes on D3D11 hardware backend");
            }
            else
            {
                var geomUnsupported=false;
                try{forced.Render(png,geomSettings,null,32,statistics:false,clipping:false);}
                catch(InvalidOperationException error) when(error.Message==Loc.Text("当前照片、外观或处理方式不支持强制 GPU，可切换为自动（Auto）回退。")){geomUnsupported=true;}
                check(geomUnsupported,"Direct Force GPU on raster with active geometry reports Force GPU unsupported when no adapter is available");
            }

            // Steep custom tone curve (3 * dy / dx = 30 > 16) exceeds GPU Bezier derivative bound and
            // must remain strictly rejected under Force GPU on all hosts.
            var steepCurveUnsupported=false;
            var steepCurveSettings=new Adjustments{Curve=ToneCurveSettings.Identity.Inserting(0.05,0.5)};
            try{forced.Render(png,steepCurveSettings,null,32,statistics:false,clipping:false);}
            catch(InvalidOperationException error) when(error.Message==Loc.Text("当前照片、外观或处理方式不支持强制 GPU，可切换为自动（Auto）回退。")){steepCurveUnsupported=true;}
            check(steepCurveUnsupported,"Direct Force GPU on raster with steep non-GPU curve remains explicitly unsupported");
        }
        var identity=engine.Render(png,new(),null,0,statistics:false,clipping:false)!;
        check(identity.WhiteBalance==null && identity.Baseline==0 && identity.Lens==null,"Raster frame has no RAW WB, baseline or lens report");
        var rgba=Bytes(identity.Image);
        for(var p=0;p<width*height;p++)for(var c=0;c<3;c++)
            if(rgba[p*4+c]!=pixels[p*3+2-c])throw new Exception("Display-sRGB identity changed an untagged RGB channel");
        check(true,"Untagged PNG keeps exact sRGB code values without a RAW sigmoid");
        check(DisplayBytes()==width*height*4,"Managed display input retains only one full RGBA8 source buffer");
        var preview=engine.RenderPreview(png,new(),null,16,false,false,false);
        check(ReferenceEquals(preview.Neutral,preview.Result) && Math.Max(preview.Result.Image.PixelWidth,preview.Result.Image.PixelHeight)==16,
            "Raster single preview uses a bounded result without a duplicate comparison frame");
        var embedded=RenderEngine.ReadEmbeddedPreview(png,7);
        check(embedded.Image!=null && Math.Max(embedded.Image.PixelWidth,embedded.Image.PixelHeight)<=7 && embedded.Width==width && embedded.Height==height,
            "Ordinary-image embedded/thumbnail adapter is bounded and reports native source dimensions");
        var frame=engine.Render(raw,new(),null,32,statistics:false,clipping:false)!;
        check(frame.WhiteBalance!=null && DisplayBytes()==0,"Switching back to RAW releases the display input and restores RAW WB");
        check(Bytes(engine.Render(png,new(),null,0,statistics:false,clipping:false)!.Image).SequenceEqual(rgba),"RAW/raster switching does not retain stale source pixels or WB");
        check(Bytes(engine.Render(tiff,new(),null,0,statistics:false,clipping:false)!.Image).SequenceEqual(rgba),
            "Classic RGB8 TIFF reaches the managed renderer with exact sRGB source values");
        var misnamedJpegFrame=engine.Render(jpegNamedDng,new(),null,0,statistics:false,clipping:false)!;
        check(misnamedJpegFrame.WhiteBalance==null && misnamedJpegFrame.Image.PixelWidth==width && misnamedJpegFrame.Image.PixelHeight==height,
            "JPEG named .DNG renders through display image loader instead of failing in RAW path");
        if(File.Exists(extlessDng))
        {
            var extlessDngFrame=engine.Render(extlessDng,new(),null,32,statistics:false,clipping:false)!;
            check(extlessDngFrame.Image.PixelWidth>0 && extlessDngFrame.Image.PixelHeight>0,
                "Extensionless DNG renders through RAW pipeline on Windows");
        }
        var tiffPreview=RenderEngine.ReadEmbeddedPreview(tiff,7);
        check(tiffPreview.Image!=null && Math.Max(tiffPreview.Image.PixelWidth,tiffPreview.Image.PixelHeight)<=7 &&
            tiffPreview.Width==width && tiffPreview.Height==height,"Classic RGB8 TIFF uses the bounded managed thumbnail adapter");
        var png16=Path.Combine(inputs,"rgb16.png");var tiff16=Path.Combine(inputs,"rgb16.tiff");
        var sigma16=Path.Combine(inputs,"sigma16.tiff");
        var sigmaPrimary=Path.Combine(inputs,"sigma-primary16.tiff");
        Save16(png16,new PngBitmapEncoder(),false);Save16(tiff16,new TiffBitmapEncoder{Compression=TiffCompressOption.None},false);
        Save16(sigmaPrimary,new TiffBitmapEncoder{Compression=TiffCompressOption.None},true,false);
        Save16(sigma16,new TiffBitmapEncoder{Compression=TiffCompressOption.None},true);
        foreach(var source in new[]{png16,tiff16,sigmaPrimary,sigma16})
        {
            identities.Add(source,Hash(source));
            var sourceWidth=source==sigma16 || source==sigmaPrimary?300:width;
            var sourceHeight=source==sigma16 || source==sigmaPrimary?200:height;
            var rendered=engine.Render(source,new(),null,0,statistics:false,clipping:false)!;
            var first=Bytes(rendered.Image);
            check(rendered.Image.PixelWidth==sourceWidth && rendered.Image.PixelHeight==sourceHeight &&
                Math.Abs(first[0]-66)<=1 && Math.Abs(first[1]-36)<=1 && Math.Abs(first[2]-5)<=1,
                "Generated TIFF/PNG16 reaches the managed renderer with correct RGB order and full primary dimensions");
            check(DisplayBytes()==(long)sourceWidth*sourceHeight*8,"Managed renderer retains the 16-bit source without truncating its cache");
            foreach(var edge in new[]{7,512})
            {
                var thumbnail=RenderEngine.ReadEmbeddedPreview(source,edge);
                check(thumbnail.Image!=null && thumbnail.Width==sourceWidth && thumbnail.Height==sourceHeight &&
                    Math.Max(thumbnail.Image.PixelWidth,thumbnail.Image.PixelHeight)==Math.Min(edge,sourceWidth),
                    "Generated TIFF/PNG16 thumbnail stays bounded and uses the full primary image");
                var thumbBytes=Bytes(thumbnail.Image!);
                var colorsMatch=thumbnail.Image!.Format==PixelFormats.Bgra32 || thumbnail.Image.Format==PixelFormats.Pbgra32;
                for(var c=0;c<3;c++)
                {
                    double fullSum=0,thumbSum=0;
                    for(var i=c;i<first.Length;i+=4)fullSum+=first[i];
                    for(var i=c;i<thumbBytes.Length;i+=4)thumbSum+=thumbBytes[i];
                    var fullMean=fullSum/(sourceWidth*sourceHeight);
                    var thumbMean=thumbSum/(thumbnail.Image.PixelWidth*thumbnail.Image.PixelHeight);
                    Console.WriteLine($"{Path.GetFileName(source)} edge={edge} BGRA channel={c} primary mean={fullMean:F4} thumbnail mean={thumbMean:F4}");
                    // 7 像素缩略图的盒子宽度不是图案周期的整数倍，均值会有约 2 的取样偏差；
                    // 通道顺序错误时偏差在 27 以上，阈值 4 仍能区分。
                    colorsMatch&=Math.Abs(fullMean-thumbMean)<=4;
                }
                check(colorsMatch,"Generated TIFF/PNG16 thumbnail remains an 8-bit bitmap with correct channel order");
                if(source==sigma16)
                    check(thumbBytes.SequenceEqual(Bytes(RenderEngine.ReadEmbeddedPreview(sigmaPrimary,edge).Image!)),
                        "Adding the Sigma preview IFD does not change primary-image thumbnail pixels");
            }
        }
        var ownExport=Path.Combine(inputs,"rawlab-export16.png");
        engine.Render(png,new(),null,0,output:ownExport);
        identities.Add(ownExport,Hash(ownExport));
        check(Bytes(engine.Render(ownExport,new(),null,0,statistics:false,clipping:false)!.Image).SequenceEqual(rgba) &&
            DisplayBytes()==width*height*8,"RawLab PNG16 export reimports through the managed renderer without changing pixels");
        var state=new Adjustments{ExposureMode=0,Lens=new(true,true,true),DisplayChromaDenoise=1,
            Hsl=new HslSettings().WithValue(0,2,24),Effects=new(-18,61,12,73,24,11,29,37),
            Geometry=new(.1,.125,.75,.75,1,true,false,2,.03,-.02)};
        state.Set(Parameter.Temperature,4200);state.Set(Parameter.Tint,44);
        var captured=JsonSerializer.Serialize(state.Capture());
        Verify(png,state,null,"edited");Verify(jpeg,new(),null,"jpeg");Verify(tiff,state,null,"tiff");
        Verify(png16,state,null,"png16");Verify(tiff16,state,null,"tiff16");Verify(sigma16,state,null,"sigma16");
        check(JsonSerializer.Serialize(state.Capture())==captured,"Raster normalization does not mutate the captured RAW-only settings");
        var store=new EditStore(Path.Combine(output,"edits"));store.Save(png,state.Capture(),null);
        var restored=new EditStore(Path.Combine(output,"edits")).Find(png)!;
        Verify(png,restored.Settings.Restore(),null,"restored");
        var master=new Adjustments();var recipe=MasterRecipe.All.First(value=>value.TintDelta!=0);
        master.ApplyMasterRecipe(recipe);master.ResolveWhiteBalance((2000,-150));
        var journal=new BatchJournal(Path.Combine(output,"batch"));
        var job=BatchJob.Create(raw,master.Capture(),recipe.LutPath,"Mixed");job.Format=ExportFormat.Png;job.LongEdge=64;
        job.OutputDirectory=Path.Combine(output,"batch-output");Directory.CreateDirectory(job.OutputDirectory);
        job.Items=[BatchItem.Create(raw) with{Selected=true},BatchItem.Create(png) with{Selected=true},BatchItem.Create(jpeg) with{Selected=true},BatchItem.Create(tiff) with{Selected=true}];
        journal.FreezeLook(job);journal.Save(job);
        master=EditorAdjustmentRules.PrepareReset(new(EditorResetKind.All),new(OriginalIdentity.Read(raw),master.Capture(),null)).Candidate!.Settings.Restore();
        BatchRunner.Run(job,journal,false,CancellationToken.None,(_,_)=>{},(input,settings,look,target,edge)=>engine.Render(input,settings,look,0,output:target,longEdge:edge));
        foreach(var item in job.Items)
        {
            check(item.Status==BatchStatus.Succeeded,"Frozen mixed RAW/raster BatchRunner publishes FINAL output");
            var agent=Path.Combine(output,"batch-agent-"+item.Id+".png");var path=Path.Combine(output,"batch-agent-"+item.Id+".json");
            File.WriteAllText(path,engine.AgentRecipe(item.Input,job.Settings.Restore(),job.Look,agent,64));RunCli(path);Compare(item.Output!,agent);
        }
        var dormant=new Adjustments { ExposureMode=0, Lens=new(true,true,true,true,"dormant-profile"), Denoise=DenoiseSettings.Clean,
            Effects=new(-21,62,13,71,22,15,27,39), DisplayChromaDenoise=2,
            Hsl=new HslSettings().WithValue(0,3,17), Geometry=new(.08,.09,.77,.74,1,true,false,2.5,.02,-.03) };
        dormant.ApplyMasterRecipe(recipe);dormant.ResolveWhiteBalance((2000,-150));dormant.Set(Parameter.Temperature,4200);dormant.Set(Parameter.Tint,44);dormant.Set(Parameter.Strength,.73);
        var dormantSnapshot=dormant.Capture();
        var rasterSourceJob=BatchJob.Create(png,dormantSnapshot,null,"Raster source");rasterSourceJob.Format=ExportFormat.Png;
        rasterSourceJob.OutputDirectory=Path.Combine(output,"batch-raster-source");Directory.CreateDirectory(rasterSourceJob.OutputDirectory);
        rasterSourceJob.Items=[BatchItem.Create(png) with{Selected=true},BatchItem.Create(raw) with{Selected=true}];
        var rasterSourceJournal=new BatchJournal(Path.Combine(output,"batch-raster-source-journal"));
        var observed=new Dictionary<string,AdjustmentSnapshot>(StringComparer.OrdinalIgnoreCase);
        BatchRunner.Run(rasterSourceJob,rasterSourceJournal,false,CancellationToken.None,(_,_)=>{},(input,state,look,target,edge)=>{
            observed[input]=state.Capture();engine.Render(input,state,look,0,output:target,longEdge:edge);
        });
        var rawKey=Path.GetFullPath(raw);AdjustmentSnapshot? effectiveRaw=null;observed.TryGetValue(rawKey,out effectiveRaw);
        check(effectiveRaw!=null,"Raster-source batch reaches the RAW target");
        if(effectiveRaw is {} rawTargetState)
        {
            check(rawTargetState.ExposureMode==1,"Raster-source batch RAW target uses RAW preview exposure default");
            check(rawTargetState.CameraWhiteBalance,"Raster-source batch RAW target uses as-shot white balance");
            check(rawTargetState.Values[(int)Parameter.Temperature]==6500,"Raster-source batch RAW target resets temperature to RAW default");
            check(rawTargetState.Values[(int)Parameter.Tint]==dormantSnapshot.Values[(int)Parameter.Tint] && rawTargetState.Values[(int)Parameter.Tint]!=0,
                "Raster-source batch RAW target preserves active recipe tint offset");
            check(rawTargetState.Lens==new LensSettings(false,false,false),"Raster-source batch RAW target disables lens correction");
            check(rawTargetState.MasterRecipeID==dormantSnapshot.MasterRecipeID && rawTargetState.Values[(int)Parameter.Strength]==dormantSnapshot.Values[(int)Parameter.Strength],
                "Raster-source batch RAW target preserves recipe identity and strength");
            check(rawTargetState.Denoise==dormantSnapshot.Denoise && rawTargetState.Effects==dormantSnapshot.Effects &&
                rawTargetState.Hsl==dormantSnapshot.Hsl && rawTargetState.Geometry==dormantSnapshot.Geometry &&
                rawTargetState.DisplayChromaDenoise==dormantSnapshot.DisplayChromaDenoise,
                "Raster-source batch RAW target retains common style settings");
        }
        var rasterKey=Path.GetFullPath(png);
        check(observed.TryGetValue(rasterKey,out var rasterTargetState) && rasterTargetState.SameAs(dormantSnapshot),
            "Mixed batch keeps the raster target snapshot unchanged while target normalization remains input-scoped");
        check(dormant.Capture().SameAs(dormantSnapshot),"Batch target normalization does not mutate the frozen source snapshot");
        var previewSettings=RenderEngine.PrepareBatchSettings(png,raw,dormant);
        check(previewSettings.Capture().SameAs(effectiveRaw!),"Batch target preview uses the same effective RAW settings as final render");

        var rasterWb = new Adjustments();
        rasterWb.SetRelativeWhiteBalance(4800, -22);
        var rasterWbFrame = engine.Render(png, rasterWb, null, 0, statistics: false, clipping: false)!;
        check(!Bytes(rasterWbFrame.Image).SequenceEqual(rgba), "SDR raster relative WB visibly shifts rendered pixels");
        var rasterProbe = engine.SampleWhiteBalance(png, new Adjustments(), null, 0, 0.5, 0.5);
        check(rasterProbe.Availability == Native.WbProbeAvailability.Available &&
              rasterProbe.ValidPixelCount > 0 &&
              rasterProbe.Temperature is >= 2000 and <= 50000 &&
              rasterProbe.Tint is >= -150 and <= 150,
            "SDR raster WB eyedropper probe samples valid relative temp/tint");
        var rawProbe = engine.SampleWhiteBalance(raw, new Adjustments(), null, 0, 0.5, 0.5);
        check(rawProbe.Availability == Native.WbProbeAvailability.Available &&
              rawProbe.Temperature is >= 2000 and <= 50000,
            "RAW WB eyedropper probe samples valid temp/tint");

        var damaged=Path.Combine(inputs,"damaged.png");File.WriteAllBytes(damaged,[137,80,78,71]);
        var rejected=false;try{engine.Render(damaged,new(),null,32);}catch(InvalidOperationException){rejected=true;}
        check(rejected,"Damaged ordinary input is rejected rather than returning the previous image");
        check(Bytes(engine.Render(png,new(),null,0,statistics:false,clipping:false)!.Image).SequenceEqual(rgba),"A valid source recovers after an ordinary-image decoding failure");
        var large=Path.Combine(inputs,"performance-2048.png");const int largeWidth=2048,largeHeight=1536;
        var largePixels=new byte[largeWidth*largeHeight*3];
        for(var p=0;p<largePixels.Length;p++)largePixels[p]=(byte)((p/3+p/largeWidth)%251);
        var encoder=new PngBitmapEncoder();encoder.Frames.Add(BitmapFrame.Create(BitmapSource.Create(largeWidth,largeHeight,96,96,PixelFormats.Rgb24,null,largePixels,largeWidth*3)));
        using(var file=File.Create(large))encoder.Save(file);
        var timings=new List<double>();var memory=new List<object>();
        for(var i=0;i<6;i++)
        {
            var watch=Stopwatch.StartNew();var adjustment=new Adjustments();adjustment.Set(Parameter.Exposure,i*.1);
            var result=engine.RenderPreview(large,adjustment,null,320,false,false,false);watch.Stop();timings.Add(watch.Elapsed.TotalMilliseconds);
            check(DisplayBytes()==(long)largeWidth*largeHeight*4 && ReferenceEquals(result.Neutral,result.Result) && engine.CachedPreviewBytes<=256L*1024*1024,
                "Repeated ordinary-image adjustment retains one source and bounded single-preview cache");
            using var process=Process.GetCurrentProcess();process.Refresh();
            memory.Add(new{iteration=i,sourceBytes=DisplayBytes(),previewBytes=engine.CachedPreviewBytes,workingSet=process.WorkingSet64,privateBytes=process.PrivateMemorySize64,osPeak=process.PeakWorkingSet64});
        }
        File.WriteAllText(Path.Combine(output,"performance-memory.json"),JsonSerializer.Serialize(new{width=largeWidth,height=largeHeight,timingsMs=timings,memory},new JsonSerializerOptions{WriteIndented=true}));
        Console.WriteLine("Raster 3MP preview timings ms: "+string.Join(",",timings.Select(value=>value.ToString("F2"))));
        check(identities.All(pair=>Hash(pair.Key).SequenceEqual(pair.Value)),"RAW and ordinary-image source bytes remain unchanged");
        engine.Dispose();check(DisplayBytes()==0,"Disposal releases the private display source buffer");
        Console.WriteLine("Raster artifacts: "+output);

        void Save(string path,BitmapEncoder encoder){encoder.Frames.Add(BitmapFrame.Create(bitmap));using var file=File.Create(path);encoder.Save(file);}
        void Save16(string path,BitmapEncoder encoder,bool sigma,bool addPreview=true)
        {
            var w=sigma?300:width;var h=sigma?200:height;var data=new byte[w*h*6];
            for(var y=0;y<h;y++)for(var x=0;x<w;x++)
            {
                var values=new[]{1234+x%12*791,9153+y%8*1279,17072+x%12*503+y%8*223};
                for(var c=0;c<3;c++){var offset=(y*w+x)*6+c*2;data[offset]=(byte)values[c];data[offset+1]=(byte)(values[c]>>8);}
            }
            var image16=BitmapSource.Create(w,h,96,96,PixelFormats.Rgb48,null,data,w*6);
            BitmapMetadata? metadata=null;
            if(sigma){metadata=new BitmapMetadata("tiff");metadata.SetQuery("/ifd/{ushort=305}","SIGMA Photo Pro 6.9.0");}
            encoder.Frames.Add(BitmapFrame.Create(image16,null,metadata,null));
            if(sigma && addPreview)
            {
                var previewPixels=Enumerable.Repeat((byte)127,160*106*3).ToArray();
                encoder.Frames.Add(BitmapFrame.Create(BitmapSource.Create(160,106,96,96,PixelFormats.Rgb24,null,previewPixels,160*3)));
            }
            using var file=File.Create(path);encoder.Save(file);
        }
        long DisplayBytes() => engine.CachedDisplayBytes;
        void Verify(string input,Adjustments settings,string? look,string name)
        {
            var gui=Path.Combine(output,name+"-gui.png");var agent=Path.Combine(output,name+"-agent.png");var path=Path.Combine(output,name+".json");
            var text=engine.AgentRecipe(input,settings,look,agent,64);using var json=JsonDocument.Parse(text);var edits=json.RootElement.GetProperty("edits");
            check(json.RootElement.GetProperty("input").GetProperty("type").GetString()=="raster" && edits.GetProperty("exposure").GetProperty("mode").GetString()=="sensor" &&
                edits.GetProperty("white_balance").GetProperty("mode").GetString()=="none","Raster Agent v4 explicitly excludes RAW exposure and WB");
            var lens=edits.GetProperty("lens_correction");check(!lens.GetProperty("distortion").GetBoolean() && !lens.GetProperty("tca").GetBoolean() && !lens.GetProperty("auto_crop").GetBoolean() &&
                lens.GetProperty("profile_id").ValueKind==JsonValueKind.Null && edits.GetProperty("denoise").GetProperty("raw_level").GetInt32()==0,"Raster Agent v4 disables all RAW-only lens/FBDD requests");
            File.WriteAllText(path,text);RunCli(path);engine.Render(input,settings,look,0,output:gui,longEdge:64);Compare(gui,agent);
        }
        void RunCli(string recipePath)
        {
            var info=new ProcessStartInfo(cli){UseShellExecute=false,RedirectStandardOutput=true,RedirectStandardError=true};
            foreach(var value in new[]{"--recipe",recipePath,"--json"})info.ArgumentList.Add(value);
            using var process=Process.Start(info)!;var stdout=process.StandardOutput.ReadToEndAsync();var stderr=process.StandardError.ReadToEndAsync();
            if(!process.WaitForExit(180000)){process.Kill(true);throw new TimeoutException("Owned raster CLI timed out");}
            Task.WaitAll(stdout,stderr);File.AppendAllText(Path.Combine(output,"cli.log"),stdout.Result+"\n"+stderr.Result+"\n");
            check(process.ExitCode==0,"Shared Windows CLI renders the actual raster/RAW v4 recipe");
        }
        void Compare(string first,string second)
        {
            BitmapSource Read(string path){using var file=File.OpenRead(path);return BitmapFrame.Create(file,BitmapCreateOptions.PreservePixelFormat,BitmapCacheOption.OnLoad);}
            var a=Read(first);var b=Read(second);check(a.Format==PixelFormats.Rgb48 && b.Format==PixelFormats.Rgb48 && a.PixelWidth==b.PixelWidth && a.PixelHeight==b.PixelHeight,"GUI/Agent/Batch outputs retain the same PNG16 format and FINAL dimensions");
            var left=new byte[a.PixelWidth*a.PixelHeight*6];var right=new byte[left.Length];a.CopyPixels(left,a.PixelWidth*6,0);b.CopyPixels(right,b.PixelWidth*6,0);
            var maxDiff=0;
            for(var i=0;i<left.Length;i+=2)
            {
                var lv=left[i] | (left[i+1] << 8);
                var rv=right[i] | (right[i+1] << 8);
                var d=Math.Abs(lv-rv);
                if(d>maxDiff)maxDiff=d;
            }
            check(maxDiff<=514,$"Independent GUI/Agent/Batch PNG16 decoded pixels match within GPU/CPU FP32 parity (maxDiff16={maxDiff})");
        }
    }
    private static byte[] Bytes(BitmapSource image){var output=new byte[image.PixelWidth*image.PixelHeight*4];new FormatConvertedBitmap(image,PixelFormats.Bgra32,null,0).CopyPixels(output,image.PixelWidth*4,0);return output;}
    private static byte[] Hash(string path){using var file=File.OpenRead(path);return SHA256.HashData(file);}
}
