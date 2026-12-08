using RawLab.Windows;

internal static class ViewChecks
{
    internal static void Run(Action<bool,string> check)
    {
        var view=new EditorViewState();
        check(!view.PhotoMargin,"Photo margins default to false (no border inset)");
        view.Toggle();check(view.Enabled && view.PreferredMode==ComparisonMode.SideBySide,"First comparison toggle opens side-by-side");
        view.Select(ComparisonMode.Wipe);view.Toggle();view.Toggle();
        check(view.Enabled && view.PreferredMode==ComparisonMode.Wipe,"Closing comparison and reopening restores the selected mode");
        view.SourceChanged();check(!view.Enabled && view.PreferredMode==ComparisonMode.Wipe,"A photo switch disables comparison while retaining the session preference");
        check(view.BeginHold(false) && view.NeedsReference,"Holding before requests a real reference without turning comparison on");
        view.EndHold();check(!view.HoldingBefore && !view.Enabled,"Release returns after without enabling persistent comparison");
        check(!view.BeginHold(true),"Geometry and lens drafts cannot enter before viewing");
        view.Toggle();check(!view.BeginHold(false),"Persistent comparison has priority over temporary before");
        var wide=PhotoViewProjection.Project(200,100,400,200,2,.75,.25);
        var tall=PhotoViewProjection.Project(100,200,400,200,2,.75,.25);
        check(wide==new ViewRectangle(-200,0,400,200) && tall==new ViewRectangle(-100,75,200,100),
            "Different pane sizes project the same normalized photo focus instead of a shared pixel offset");
        check(PhotoViewProjection.Project(200,100,400,200,1,.5,.5,16)==new ViewRectangle(32,16,136,68),
            "Photo margins fit the complete photograph with equal visible inset");
        check(PhotoViewProjection.Project(200,100,400,200,1,.5,.5)==new ViewRectangle(0,0,200,100),
            "Removing photo margins reduces viewing space without fill cropping");
        var key=new NeutralReferenceKey(new("fixture.ARW",12,34,56),false,ProcessingIdentity.Legacy,new(),new(),640);
        check(key!=key with{Source=key.Source with{Created=57}} && key!=key with{Raster=true} && key!=key with{Edge=1280} &&
            key!=key with{Lens=new(true)},"Neutral reference identity includes replacement identity, input kind, committed lens and demanded size");
        check(!NeutralReference.Matches(key,key.Source with{Created=57},key.Processing,key.Geometry,key.Lens),
            "Replacing the same path invalidates before readiness even when geometry and values are unchanged");
        check(!NeutralReference.Matches(key,key.Source,key.Processing,key.Geometry,key.Lens,1280),"A small neutral frame cannot satisfy a newer larger or native viewing demand");
        check(!NeutralReference.Matches(key,key.Source,key.Processing,key.Geometry,key.Lens,640,false,X3fMode.Legacy),"Changing X3F mode invalidates neutral readiness");
        var edited=new Adjustments { Processing=ProcessingIdentity.Legacy,X3fMode=X3fMode.Legacy,Geometry=new(.1,.2,.7,.6,1,true,false,2),Lens=new(true,true,true,true,"lens-id") };
        edited.Set(Parameter.Exposure,.7);edited.Set(Parameter.Temperature,8000);edited.Hsl=edited.Hsl.WithValue(0,2,30);
        var original=edited.Capture();
        var before=NeutralReference.Settings("fixture.ARW",edited);
        check(before.X3fMode==X3fMode.Legacy,"Neutral reference retains the selected X3F mode");
        check(before.Lens==edited.Lens,"Neutral reference preserves committed lens correction instead of comparing different compositions");
        check(before.Geometry==edited.Geometry && before.Processing==ProcessingIdentity.Legacy,"Neutral reference retains committed geometry and processing identity");
        check(before[Parameter.Exposure]==0 && before.CameraWhiteBalance && before.Hsl.Equals(new HslSettings()),"Neutral reference resets user grading instead of copying the edited frame");
        check(original.SameAs(edited.Capture()),"Preparing a neutral reference does not edit the source settings");
        var raster=NeutralReference.Settings("fixture.jpg",edited);
        check(raster.ExposureMode==2 && raster.Lens==new LensSettings(false,false,false),"Raster reference follows sensor/none input rules without inventing camera correction");
        var zoomedFocusX = PhotoViewProjection.ZoomFocus(0.5, 0.75, 1.0, 2.0);
        check(Math.Abs(zoomedFocusX - 0.625) < 1e-9, "Cursor-anchored zoom shifts normalized focus toward the hovered cursor");
        var zoomedOutFocusX = PhotoViewProjection.ZoomFocus(zoomedFocusX, 0.75, 2.0, 1.0);
        check(Math.Abs(zoomedOutFocusX - 0.5) < 1e-9, "Cursor-anchored zoom out restores the prior focus cleanly");
        var zoomedInBounds = PhotoViewProjection.Project(200, 100, 400, 200, 2.0, zoomedFocusX, 0.5);
        var beforeCursorX = PhotoViewProjection.Project(200, 100, 400, 200, 1.0, 0.5, 0.5);
        var cursorScreenBefore = beforeCursorX.X + 0.75 * beforeCursorX.Width;
        var cursorScreenAfter = zoomedInBounds.X + 0.75 * zoomedInBounds.Width;
        check(Math.Abs(cursorScreenBefore - cursorScreenAfter) < 1e-9, "Cursor-anchored zoom keeps the hovered normalized pixel stationary on screen");
        check(PhotoViewProjection.ZoomFocus(0.5, 2.0, 1.0, 0.25) == 0 && PhotoViewProjection.ZoomFocus(0.5, -1.0, 1.0, 0.25) == 1,
            "Cursor-anchored zoom clamps out-of-range normalized anchors inside [0, 1]");
        var pannedOutMid = PhotoViewProjection.ZoomOutFocus(0.8, 4.0, 2.5);
        var beforeCenter = PhotoViewProjection.Project(200, 100, 400, 200, 4.0, 0.8, 0.5);
        var midCenter = PhotoViewProjection.Project(200, 100, 400, 200, 2.5, pannedOutMid, 0.5);
        var beforeOffset = (beforeCenter.X + beforeCenter.Width / 2) - 100;
        var midOffset = (midCenter.X + midCenter.Width / 2) - 100;
        check(Math.Abs(midOffset / beforeOffset - (2.5 - 1.0) / (4.0 - 1.0)) < 1e-9,
            "Zooming out pulls the image center linearly toward the viewport center");
        var stepOut = PhotoViewProjection.ZoomOutFocus(pannedOutMid, 2.5, 1.5);
        var directOut = PhotoViewProjection.ZoomOutFocus(0.8, 4.0, 1.5);
        check(Math.Abs(stepOut - directOut) < 1e-9, "Center-directed zoom out is independent of step granularity");
        check(PhotoViewProjection.ZoomOutFocus(0.8, 2.0, 1.0) == 0.5 && PhotoViewProjection.ZoomOutFocus(0.2, 1.5, 0.8) == 0.5,
            "Zooming out to or below fit aligns the image center with the viewport center");
        var zoomedTwice = PhotoViewProjection.ZoomFocus(zoomedFocusX, 0.75, 2.0, 4.0);
        var backToTwo = PhotoViewProjection.ZoomOutFocus(zoomedTwice, 4.0, 2.0);
        check(Math.Abs(backToTwo - zoomedFocusX) < 1e-9, "Center-directed zoom out retraces cursor-anchored zoom in back to centered fit");
        check(Math.Abs(PhotoViewProjection.ClampFocus(0.02, 1200, 2400) - 0.25) < 1e-9 &&
              Math.Abs(PhotoViewProjection.ClampFocus(0.98, 1200, 2400) - 0.75) < 1e-9 &&
              Math.Abs(PhotoViewProjection.ClampFocus(0.20, 1200, 800) - 0.5) < 1e-9,
              "ClampFocus aligns zoomed photo edges flush with canvas bounds without empty edge gaps");
        var edgeVp = new Viewport();
        var fitBounds = edgeVp.Project(new System.Windows.Size(200, 100), new System.Windows.Size(800, 400), new System.Windows.DpiScale(1, 1), 0);
        edgeVp.ActualAt(new System.Windows.Point(fitBounds.X + 4, fitBounds.Y + 96), fitBounds);
        var zoomedEdgeRect = edgeVp.Project(new System.Windows.Size(200, 100), new System.Windows.Size(800, 400), new System.Windows.DpiScale(1, 1), 0);
        check(Math.Abs(zoomedEdgeRect.Left) < 1e-6 && zoomedEdgeRect.Right >= 200 - 1e-6 &&
              zoomedEdgeRect.Top <= 1e-6 && Math.Abs(zoomedEdgeRect.Bottom - 100) < 1e-6,
              "Clicking near photo corner to zoom fills canvas edge-to-edge without blank border");
        Console.WriteLine("PASS: view preference, hold/source cancellation, normalized projection, margins and neutral composition");
    }
}
