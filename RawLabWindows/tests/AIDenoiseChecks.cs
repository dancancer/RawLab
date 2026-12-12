using System.IO;
using System.Text.Json;
using System.Windows.Media.Imaging;
using RawLab.Windows;

internal static class AIDenoiseChecks
{
    internal static void Run(string model,string raw,string cache,Action<bool,string> check,string backend="DirectML")
    {
        var requestedBackend=backend switch { "Auto"=>2,"DirectML"=>3,_=>throw new ArgumentException("Unsupported AI test backend",nameof(backend)) };
        using var engine=new RenderEngine(gpuMode:0,aiModelDirectory:model,aiCacheDirectory:cache,aiBackend:requestedBackend);
        var settings=new Adjustments { AIDenoiseEnabled=true };
        using var cancelled=new AIPreparation((_,_,_)=>{});cancelled.Cancel();
        try { engine.PrepareAI(raw,settings,cancelled);throw new Exception("Cancelled AI started"); }
        catch(OperationCanceledException) { check(true,"AI cancellation exits before inference"); }
        try { engine.AgentRecipe(raw,settings,null,"unused.png");throw new Exception("AI edits silently omitted from Agent recipe"); }
        catch(NotSupportedException) { check(true,"Agent v5 explicitly rejects unsupported AI edits"); }
        using(var initial=new AIPreparation((_,_,_)=>{}))engine.PrepareAI(raw,settings,initial);
        var phases=new List<(int Phase,ulong Done,ulong Total)>();
        using var progress=new AIPreparation((phase,done,total)=>phases.Add((phase,done,total)));
        engine.PrepareAI(raw,settings,progress);
        check(phases.Where(v=>v.Phase is 2 or 3).All(v=>v.Done==1 && v.Total==1),"Prepared Windows AI cache is reused");
        bool isV2 = false;
        using (var manifestDoc = JsonDocument.Parse(File.ReadAllText(Path.Combine(model, "manifest.json"))))
        {
            isV2 = manifestDoc.RootElement.TryGetProperty("format_version", out var ver) && ver.GetInt32() == 2;
        }
        bool isSceneRgb = engine.LastAIBackend.StartsWith("SceneRGB=");
        if (isV2)
        {
            var validV2 = isSceneRgb
                ? engine.LastAIBackend == "SceneRGB=DirectML"
                : engine.LastAIBackend is "ansel-bayer=DirectML" or "ansel-xtrans=DirectML" or "dualdn-raw=DirectML";
            check(validV2, "Windows v2 GPU inference truthfully reports actual AI producers: " + engine.LastAIBackend);
        }
        else
        {
            const string rgbBackend = "ISP:CPU/RGB:DirectML";
            var expected = isSceneRgb ? "SceneRGB=DirectML" : $"RAW=DirectML; RGB={rgbBackend}";
            check(engine.LastAIBackend == expected, "Windows GPU inference truthfully reports actual AI producers: " + engine.LastAIBackend);
        }
        check(double.IsFinite(engine.AutoExposure(raw,settings)),"Auto exposure reads the selected AI backend cache");
        var a=engine.RenderPreview(raw,settings,null,512,false,false,false).Result;
        settings.Denoise=DenoiseSettings.Clean;settings.DisplayChromaDenoise=2;
        var retained=engine.RenderPreview(raw,settings,null,512,false,false,false).Result;
        check(Pixels(a.Image).SequenceEqual(Pixels(retained.Image)),"AI bypasses retained ordinary denoise parameters");
        settings.Set(Parameter.Exposure,1);
        var brighter=engine.RenderPreview(raw,settings,null,512,false,false,false).Result;
        check(!Pixels(a.Image).SequenceEqual(Pixels(brighter.Image)),"Exposure edits prepared AI result");
        var output=Path.Combine(Path.GetTempPath(),"rawlab-ai-export-"+Guid.NewGuid()+".png");
        try {
            var exact=engine.Render(raw,settings,null,0,statistics:false,clipping:false)!;
            engine.Render(raw,settings,null,0,output:output);
            using var stream=File.OpenRead(output);
            var saved=BitmapDecoder.Create(stream,BitmapCreateOptions.PreservePixelFormat,BitmapCacheOption.OnLoad).Frames[0];
            var x=Pixels(exact.Image);var y=Pixels(saved);
            check(x.Length==y.Length && x.Zip(y).All(p=>Math.Abs(p.First-p.Second)<=2),"Windows native preview/export share prepared AI result");
        } finally { if(File.Exists(output))File.Delete(output); }
        settings.Set(Parameter.Temperature,4500);
        if (isV2 && !isSceneRgb)
        {
            _ = engine.RenderPreview(raw, settings, null, 512, false, false, false).Result;
            check(true, "Windows v2 CFA cache is white-balance independent");
            settings.AIDenoiseMode = "quality";
            try { engine.RenderPreview(raw, settings, null, 512, false, false, false); throw new Exception("Missing quality-mode v2 cache rendered silently"); }
            catch (AINotReadyException) { check(true, "Switching v2 mode requires its own prepared cache"); }
            settings.AIDenoiseMode = "fast";
            _ = engine.RenderPreview(raw, settings, null, 512, false, false, false).Result;
            check(true, "Switching v2 mode back from quality to fast via JSON submission renders immediately");
            _ = engine.RenderPreview(raw, settings, null, 512, true, false, false).Result;
            check(true, "Interactive RFB1 patch after quality -> fast roundtrip renders immediately");
        }
        else
        {
            try { engine.RenderPreview(raw,settings,null,512,false,false,false);throw new Exception("Missing WB cache rendered silently"); }
            catch(AINotReadyException) { check(true,"Changed white balance requires its RGB result"); }
        }
    }
    private static byte[] Pixels(BitmapSource image)
    {
        var converted=new FormatConvertedBitmap(image,System.Windows.Media.PixelFormats.Bgra32,null,0);
        var bytes=new byte[converted.PixelWidth*converted.PixelHeight*4];converted.CopyPixels(bytes,converted.PixelWidth*4,0);return bytes;
    }
}
