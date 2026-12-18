# Build a multi-resolution Windows icon for Explorer, the app header and notification area.
Add-Type -AssemblyName System.Drawing
$sizes = 16,20,24,32,40,48,64,128,256
$images = foreach ($size in $sizes) {
    $bmp = [Drawing.Bitmap]::new($size, $size)
    $g = [Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'
    $g.ScaleTransform($size / 64.0, $size / 64.0)
    $tile = [Drawing.Drawing2D.GraphicsPath]::new()
    $tile.AddArc(1,1,27,27,180,90)
    $tile.AddArc(36,1,27,27,270,90)
    $tile.AddArc(36,36,27,27,0,90)
    $tile.AddArc(1,36,27,27,90,90)
    $tile.CloseFigure()
    $bg = [Drawing.SolidBrush]::new([Drawing.Color]::FromArgb(16,33,51))
    $g.FillPath($bg,$tile)
    $ink = [Drawing.Drawing2D.LinearGradientBrush]::new(
        [Drawing.Point]::new(32,11),[Drawing.Point]::new(32,53),
        [Drawing.Color]::FromArgb(111,255,199),[Drawing.Color]::FromArgb(70,174,255))
    # Forward-leaning G with a separate speed stripe.
    $points = 55,13, 49,22, 29,22, 17,41, 36,41, 40,35, 29,35, 34,27, 55,27, 41,50, 14,50, 7,42, 25,13
    $shape = for ($i=0; $i -lt $points.Count; $i+=2) {
        [Drawing.Point]::new($points[$i],$points[$i+1])
    }
    $g.FillPolygon($ink,[Drawing.Point[]]$shape)
    $g.FillPolygon($ink,[Drawing.Point[]]@([Drawing.Point]::new(7,22),[Drawing.Point]::new(12,13),
        [Drawing.Point]::new(20,13),[Drawing.Point]::new(15,22)))
    $stream = [IO.MemoryStream]::new()
    $bmp.Save($stream,[Drawing.Imaging.ImageFormat]::Png)
    ,$stream.ToArray()
    foreach ($obj in $stream,$g,$tile,$bg,$ink,$bmp) { $obj.Dispose() }
}
$file = [IO.BinaryWriter]::new([IO.File]::Create("$PSScriptRoot/.sdk/Glide.ico"))
try {
    $file.Write([uint16]0)
    $file.Write([uint16]1)
    $file.Write([uint16]$sizes.Count)
    $offset = 6 + 16 * $sizes.Count
    for ($i=0; $i -lt $sizes.Count; ++$i) {
        $dim = $sizes[$i] % 256
        $file.Write([byte[]]@($dim,$dim,0,0))
        $file.Write([uint16]1)
        $file.Write([uint16]32)
        $file.Write([int]$images[$i].Length)
        $file.Write([int]$offset)
        $offset += $images[$i].Length
    }
    foreach ($image in $images) { $file.Write([byte[]]$image) }
} finally { $file.Dispose() }
