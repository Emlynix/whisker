# Compares two screenshot folders made by tools/shots.ps1, pixel by pixel.
#
#   pwsh tools/diff.ps1 -A build/shots/rust -B build/shots/cpp [-Out build/shots/diff]
#
# Prints, per picture, how many pixels differ, the largest channel
# difference and the box around the differences; writes a picture with
# the differing pixels in red when -Out is given.
[CmdletBinding(PositionalBinding = $false)]
param(
    [Parameter(Mandatory = $true)][string]$A,
    [Parameter(Mandatory = $true)][string]$B,
    [string]$Out = ""
)
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
Add-Type -ReferencedAssemblies System.Drawing.Common, System.Drawing.Primitives, System.Runtime.InteropServices, System.Private.Windows.GdiPlus, System.Private.Windows.Core @"
using System; using System.Drawing; using System.Drawing.Imaging; using System.Runtime.InteropServices;
public class PixDiff {
  public static string Run(string a, string b, string outPath) {
    using (var x = new Bitmap(a)) using (var y = new Bitmap(b)) {
      if (x.Width != y.Width || x.Height != y.Height) return "SIZE " + x.Width + "x" + x.Height + " vs " + y.Width + "x" + y.Height;
      var rect = new Rectangle(0, 0, x.Width, x.Height);
      var dx = x.LockBits(rect, ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
      var dy = y.LockBits(rect, ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
      int n = dx.Stride * x.Height; var pa = new byte[n]; var pb = new byte[n];
      Marshal.Copy(dx.Scan0, pa, 0, n); Marshal.Copy(dy.Scan0, pb, 0, n);
      x.UnlockBits(dx); y.UnlockBits(dy);
      int count = 0, max = 0, l = x.Width, t = x.Height, r = -1, bt = -1;
      var po = (byte[])pa.Clone();
      for (int py = 0; py < x.Height; py++) for (int px = 0; px < x.Width; px++) {
        int i = py * dx.Stride + px * 4, d = 0;
        for (int c = 0; c < 3; c++) d = Math.Max(d, Math.Abs(pa[i + c] - pb[i + c]));
        if (d == 0) continue;
        count++; max = Math.Max(max, d);
        l = Math.Min(l, px); t = Math.Min(t, py); r = Math.Max(r, px); bt = Math.Max(bt, py);
        po[i] = 0; po[i + 1] = 0; po[i + 2] = 255; po[i + 3] = 255;
      }
      if (count > 0 && outPath != "") using (var o = new Bitmap(x.Width, x.Height, PixelFormat.Format32bppArgb)) {
        var d2 = o.LockBits(rect, ImageLockMode.WriteOnly, PixelFormat.Format32bppArgb);
        Marshal.Copy(po, 0, d2.Scan0, n); o.UnlockBits(d2); o.Save(outPath);
      }
      return count == 0 ? "same" : "DIFF " + count + " px, max " + max + ", box " + l + "," + t + " - " + r + "," + bt;
    }
  }
}
"@
if ($Out) { New-Item -ItemType Directory -Force $Out | Out-Null; $Out = (Resolve-Path $Out).Path }
$bad = 0
foreach ($f in Get-ChildItem $A -Filter *.png | Sort-Object Name) {
    $other = Join-Path $B $f.Name
    if (-not (Test-Path $other)) { "{0,-28} missing in B" -f $f.BaseName; $bad++; continue }
    $res = [PixDiff]::Run($f.FullName, (Resolve-Path $other).Path, $(if ($Out) { "$Out/$($f.Name)" } else { "" }))
    if ($res -ne "same") { $bad++ }
    "{0,-28} {1}" -f $f.BaseName, $res
}
"$bad differing"
exit $(if ($bad) { 1 } else { 0 })
