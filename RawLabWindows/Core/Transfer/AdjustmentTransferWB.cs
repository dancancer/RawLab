using F = RawLab.Windows.AdjustmentField;
using static RawLab.Windows.AdjustmentPayload;

namespace RawLab.Windows;

internal static class AdjustmentTransferWB
{
    private sealed record Resolved(bool Camera,double Temperature=6500,double Tint=0)
    {
        public bool Equals(Resolved? other)=>other!=null && Camera==other.Camera && (float)Temperature==(float)other.Temperature && (float)Tint==(float)other.Tint;
        public override int GetHashCode()=>HashCode.Combine(Camera,(float)Temperature,(float)Tint);
    }
    private static Resolved Camera(AdjustmentSnapshot s)
    {
        if(s.AsShotTemperature is not {} temperature || s.AsShotTint is not {} tint ||
            !double.IsFinite(temperature) || !double.IsFinite(tint) || temperature is <2000 or >50000 || tint is <-150 or >150)
            throw new AdjustmentTransferException(AdjustmentFailure.Incompatible,"target camera white balance unavailable");
        return new(false,temperature,tint);
    }
    private static Resolved Render(AdjustmentSnapshot s)
    {
        var r=s.Restore().Request("",null,0,null);return new(r.WbMode==0,r.Temperature,r.Tint);
    }
    private static void Require(bool valid,string field="color.white_balance")
    {if(!valid)throw new AdjustmentTransferException(AdjustmentFailure.Unrepresentable,field);}
    private static void RequireCalibration(AdjustmentSnapshot s)
    {
        s = s.Normalized();
        if(s.IsLegacyMasterRecipeActive && (s.Values[(int)Parameter.Tint]*AdjustmentTransfer.Scale(s)!=0 || !s.CameraWhiteBalance)) _=Camera(s);
    }
    private static AdjustmentSnapshot Set(AdjustmentSnapshot s,bool camera,double temperature,double tint)
    {
        s = s.Normalized();
        var values=(double[])s.Values.Clone();values[(int)Parameter.Temperature]=temperature;values[(int)Parameter.Tint]=tint;
        var result=s with {CameraWhiteBalance=camera,Values=values};_=result.Restore();return result;
    }
    private static Resolved Resolve(bool camera,double? temperature,double tint,bool relative,AdjustmentRecipeContext? recipe,
        bool sourceIsRaw,bool targetIsRaw,AdjustmentSnapshot target)
    {
        if(!targetIsRaw)return new(true);
        var offset=tint*(relative ? recipe?.Strength ?? 1 : 1);
        if(camera && offset==0)return new(true);
        if(camera || relative)_=Camera(target);
        var finalTint=relative ? target.AsShotTint!.Value+offset : offset;
        Require(finalTint is >=-150 and <=150,F.Tint.ID());
        return new(false,camera ? target.AsShotTemperature!.Value : temperature!.Value,finalTint);
    }
    private static AdjustmentSnapshot ApplyResolved(Resolved desired,AdjustmentSnapshot s)
    {
        if(desired.Camera)return Set(s,true,s.AsShotTemperature ?? 6500,s.IsLegacyMasterRecipeActive ? 0 : s.AsShotTint ?? 0);
        var tint=(double)desired.Tint;
        if(s.IsLegacyMasterRecipeActive) {
            _=Camera(s);var delta=tint-s.AsShotTint!.Value;var scale=AdjustmentTransfer.Scale(s);
            Require(scale!=0 || delta==0);tint=scale==0 ? 0 : delta/scale;
            var tintModel=F.Tint.Spec().WindowsModel;
            if(double.IsFinite(tint) && tintModel.Min is {} min && tintModel.Max is {} max && (tint<min || tint>max)) {
                var clamped=Set(s,false,desired.Temperature,Math.Clamp(tint,min,max));
                if(Render(clamped)==desired)return clamped;
            }
        }
        var result=Set(s,false,desired.Temperature,tint);
        if(Render(result)!=desired) {
            foreach(var neighbor in new[]{Math.BitDecrement(tint),Math.BitIncrement(tint)}) {
                try {var candidate=Set(s,false,desired.Temperature,neighbor);if(Render(candidate)==desired)return candidate;}
                catch(ArgumentException) { }
            }
        }
        Require(Render(result)==desired);return result;
    }
    internal static AdjustmentSnapshot Apply(AdjustmentPayload p,AdjustmentSnapshot target,AdjustmentSnapshot s,
        AdjustmentTransferContext context,bool fullRecipe,bool changed)
    {
        target = target.Normalized();
        s = s.Normalized();
        var srcLegacyRecipe = p.Source.Recipe != null && !p.Source.Recipe.StacksBase;
        var dstLegacyRecipe = s.IsLegacyMasterRecipeActive;
        var targetLegacyRecipe = target.IsLegacyMasterRecipeActive;
        var selected=p.Fields.Intersect(AdjustmentFields.WhiteBalance).ToHashSet();
        if (!p.Source.IsRaw && context.IsRaw)
        {
            var wbMode = Text(p[F.WhiteBalanceMode]);
            var relTemp = Number(p[F.Temperature]);
            var relTint = Number(p[F.Tint]);
            if (wbMode == "relative" || relTemp != null)
            {
                if (Math.Abs((relTemp ?? 6500.0) - 6500.0) > 1e-6 || Math.Abs(relTint ?? 0.0) > 1e-6)
                    context.OnTransferNotice?.Invoke(AdjustmentTransferNotice.IgnoredRelativeWhiteBalance);
                selected.Clear();
            }
            else if (!srcLegacyRecipe || !selected.Contains(F.Tint))
            {
                selected.Clear();
            }
        }
        if(selected.Count==0) {
            if (targetLegacyRecipe && s.IsOverlayRecipeActive)
            {
                if (context.IsRaw && !target.CameraWhiteBalance)
                    return Set(s, false, target.Values[(int)Parameter.Temperature], 0);
                return Set(s, true, context.IsRaw ? (s.AsShotTemperature ?? 6500) : 6500, context.IsRaw ? (s.AsShotTint ?? 0) : 0);
            }
            if(context.IsRaw && changed && (targetLegacyRecipe || dstLegacyRecipe) && Render(s)!=Render(target)) {
                RequireCalibration(target);var desired=Render(target);s=ApplyResolved(desired,s);
                if(target.CameraWhiteBalance && dstLegacyRecipe) {
                    var camera=s with {CameraWhiteBalance=true};if(Render(camera)==desired)s=camera;
                }
            }
            return s;
        }
        if(!context.IsRaw && p.Source.IsRaw) {
            var neutral=new Dictionary<F,System.Text.Json.JsonElement> {
                [F.WhiteBalanceMode]=Value("camera"),[F.Temperature]=Value<object?>(null),
                [F.Tint]=!srcLegacyRecipe ? Value<object?>(null) : Value(0)
            };
            var sourceRecipe=MasterRecipe.Find(p.Source.Recipe?.ID);
            var recipeTint=sourceRecipe?.TintDelta;
            var legacyTint=(p.Source.Recipe?.SettingsVersion ?? 5)<=4 ? sourceRecipe?.LegacyDefaults?.TintDelta : null;
            var defaultRecipeTint=fullRecipe && srcLegacyRecipe && ((recipeTint!=null && Number(p[F.Tint])==recipeTint) ||
                (legacyTint!=null && Number(p[F.Tint])==legacyTint));
            if(!neutral.All(pair=>p[pair.Key]==null || Same(p[pair.Key],pair.Value) || pair.Key==F.Tint && defaultRecipeTint))
                throw new AdjustmentTransferException(AdjustmentFailure.Incompatible,"color.white_balance");
            if(!fullRecipe)return s;
            if(!srcLegacyRecipe) return Set(s, true, 6500, 0);
        }
        var previousValues=AdjustmentTransferValues.Values(new(new("",0,0,0),target,null),context);
        if(!changed && context.IsRaw==p.Source.IsRaw && AdjustmentTransfer.Recipe(target)==p.Source.Recipe && selected.All(f=>Same(p[f],previousValues[f])))return s;
        var mode=Text(p[F.WhiteBalanceMode]);var temperature=p[F.Temperature];var tint=p[F.Tint];
        if(selected.SetEquals(AdjustmentFields.WhiteBalance)) {
            if (!context.IsRaw && !p.Source.IsRaw) {
                if (mode == "relative" && Number(temperature) is {} temp && Number(tint) is {} t) {
                    return Set(s, true, temp, t);
                }
                return Set(s, true, 6500, 0);
            }
            var camera=mode=="camera" || mode=="none" && p.Source.Recipe!=null;
            var desired=Resolve(camera,Number(temperature),Number(tint) ?? 0,srcLegacyRecipe || mode=="camera",srcLegacyRecipe ? p.Source.Recipe : null,p.Source.IsRaw,context.IsRaw,target);
            if(fullRecipe) {
                s=Set(s,mode!="temperature",Number(temperature) ?? s.AsShotTemperature ?? 6500,Number(tint) ?? (dstLegacyRecipe ? 0 : s.AsShotTint ?? 0));
                if(context.IsRaw && Render(s)!=desired) {
                    s=ApplyResolved(desired,s);if(camera)s=s with {CameraWhiteBalance=true};
                    Require(Render(s)==desired);
                }
            } else if(context.IsRaw)s=ApplyResolved(desired,s);
            return s;
        }
        if(!context.IsRaw) {
            if (p.Source.IsRaw) return s;
            if (mode == "none") {
                if (Number(temperature) != null || Number(tint) != null)
                    throw new AdjustmentTransferException(AdjustmentFailure.Incompatible, "select white balance mode with temperature/tint");
                return Set(s, true, 6500, 0);
            }
            var nextTemp = Number(temperature) ?? s.Values[(int)Parameter.Temperature];
            var nextTint = Number(tint) ?? s.Values[(int)Parameter.Tint];
            return Set(s, true, nextTemp, nextTint);
        }
        var cameraMode=mode!=null ? mode!="temperature" : target.CameraWhiteBalance;
        if(temperature!=null && (cameraMode ? !Null(temperature) : Number(temperature)==null))
            throw new AdjustmentTransferException(AdjustmentFailure.Incompatible,"select white balance mode with temperature");
        if(tint!=null && (cameraMode ? Number(tint)!=null && !srcLegacyRecipe : Null(tint)))
            throw new AdjustmentTransferException(AdjustmentFailure.Incompatible,"select white balance mode with tint");
        RequireCalibration(target);var previous=Render(target);Resolved request;
        if(cameraMode) {
            double offset;
            if(tint!=null)offset=(Number(tint) ?? 0)*(srcLegacyRecipe ? p.Source.Recipe!.Strength : 1);
            else if(targetLegacyRecipe)offset=target.Values[(int)Parameter.Tint]*AdjustmentTransfer.Scale(target);
            else if(target.CameraWhiteBalance)offset=0;
            else {_=Camera(target);offset=previous.Tint-target.AsShotTint!.Value;}
            if(temperature==null && !target.CameraWhiteBalance)Require((float)previous.Temperature==(float)Camera(target).Temperature,"unselected white balance temperature");
            if(offset==0)request=new(true);
            else {_=Camera(target);var finalTint=target.AsShotTint!.Value+offset;Require(finalTint is >=-150 and <=150,F.Tint.ID());request=new(false,target.AsShotTemperature!.Value,finalTint);}
            if(!dstLegacyRecipe && offset!=0 && mode==null && !changed)
                throw new AdjustmentTransferException(AdjustmentFailure.Incompatible,"select white balance mode with relative tint");
            if(!dstLegacyRecipe && offset!=0 && mode!=null && tint==null)
                throw new AdjustmentTransferException(AdjustmentFailure.Unrepresentable,"unselected white balance tint");
        } else {
            var fixedTemperature=Number(temperature) ?? (previous.Camera ? Camera(target).Temperature : previous.Temperature);
            var fixedTint=Number(tint) is {} value ? srcLegacyRecipe ? Camera(target).Tint+value*p.Source.Recipe!.Strength : value
                : previous.Camera ? Camera(target).Tint : previous.Tint;
            Require(fixedTint is >=-150 and <=150,F.Tint.ID());request=new(false,fixedTemperature,fixedTint);
        }
        s=ApplyResolved(request,s);
        if(cameraMode && dstLegacyRecipe)s=s with {CameraWhiteBalance=true};
        if(!changed)s=Set(s,mode==null ? target.CameraWhiteBalance : s.CameraWhiteBalance,
            temperature==null ? target.Values[(int)Parameter.Temperature] : s.Values[(int)Parameter.Temperature],
            tint==null ? target.Values[(int)Parameter.Tint] : s.Values[(int)Parameter.Tint]);
        Require(Render(s)==request);return s;
    }
}
