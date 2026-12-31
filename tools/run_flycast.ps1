# Roda uma CDI em uma cópia própria do Flycast, manda teclas, tira fotos da janela e grava o log serial.
# Encerra somente o processo aberto aqui.
#   -Keys "s:tecla[:ms],..."  tecla virtual em decimal aos s segundos (13 = Enter = Start), segura por ms
param([string]$Name="dev",[int]$Seconds=55,[string]$Keys="16:13",[string]$Shots="",[string]$Tag="",[string]$Slot="")
$root=Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path); $t="$root\test"
if(-not $Tag){$Tag=$Name}; if(-not $Slot){$Slot=$Tag}
$fc="$t\fc_$Slot"; if(-not(Test-Path $fc)){Copy-Item "$env:USERPROFILE\Downloads\Flycast-dev" $fc -Recurse}
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;using System.Runtime.InteropServices;
public class W{public struct R{public int l,t,r,b;} public delegate bool CB(IntPtr h,IntPtr l);
[DllImport("user32.dll")]public static extern bool PrintWindow(IntPtr h,IntPtr dc,uint f);
[DllImport("user32.dll")]public static extern bool GetWindowRect(IntPtr h,out R r);
[DllImport("user32.dll")]public static extern bool EnumWindows(CB c,IntPtr l);
[DllImport("user32.dll")]public static extern uint GetWindowThreadProcessId(IntPtr h,out uint p);
[DllImport("user32.dll")]public static extern bool IsWindowVisible(IntPtr h);
[DllImport("user32.dll",CharSet=CharSet.Unicode)]public static extern int GetWindowText(IntPtr h,System.Text.StringBuilder s,int n);
[DllImport("user32.dll")]public static extern bool PostMessage(IntPtr h,uint m,IntPtr w,IntPtr l);
[DllImport("user32.dll")]public static extern uint MapVirtualKey(uint c,uint t);
public static IntPtr Game(uint pid){IntPtr f=IntPtr.Zero;EnumWindows((h,l)=>{uint p;GetWindowThreadProcessId(h,out p);if(p==pid&&IsWindowVisible(h)){var t=new System.Text.StringBuilder(200);GetWindowText(h,t,200);if(t.Length>0&&!t.ToString().Contains("Serial"))f=h;}return true;},IntPtr.Zero);return f;}
public static void Key(IntPtr h,int vk,int ms){bool ext=vk>=33&&vk<=46;uint sc=MapVirtualKey((uint)vk,0);long l=1L+(long)sc*65536L+(ext?0x1000000L:0L);PostMessage(h,0x100,(IntPtr)vk,(IntPtr)l);System.Threading.Thread.Sleep(ms);PostMessage(h,0x101,(IntPtr)vk,(IntPtr)(l+0xC0000000L));}
public static void Half(IntPtr h,int vk,bool up){bool ext=vk>=33&&vk<=46;uint sc=MapVirtualKey((uint)vk,0);long l=1L+(long)sc*65536L+(ext?0x1000000L:0L);PostMessage(h,(uint)(up?0x101:0x100),(IntPtr)vk,(IntPtr)(up?l+0xC0000000L:l));}}
"@
$p=Start-Process -PassThru "$fc\flycast.exe" -ArgumentList "`"$t\$Name.cdi`"" -WorkingDirectory $fc
$t0=Get-Date; $ev=@()
foreach($k in ($Keys -split ',')){if($k){$a=$k -split ':';if($a.Count -gt 2){$ev+=[pscustomobject]@{T=[double]$a[0];K=[int]$a[1];S=$false;H=1};$ev+=[pscustomobject]@{T=[double]$a[0]+[int]$a[2]/1000;K=[int]$a[1];S=$false;H=2}}else{$ev+=[pscustomobject]@{T=[double]$a[0];K=[int]$a[1];S=$false;H=0}}}}
foreach($s in ($Shots -split ',')){if($s){$ev+=[pscustomobject]@{T=[double]$s;K=0;S=$true}}}
foreach($e in ($ev|Sort-Object T)){
  $w=$e.T-((Get-Date)-$t0).TotalSeconds; if($w -gt 0){Start-Sleep -Milliseconds ([int]($w*1000))}
  $p.Refresh(); if($p.HasExited){"FECHOU aos $($e.T)";break}
  $h=[W]::Game([uint32]$p.Id)
  if($e.S){$r=New-Object W+R;[W]::GetWindowRect($h,[ref]$r)|Out-Null;$b=New-Object Drawing.Bitmap ($r.r-$r.l),($r.b-$r.t);$g=[Drawing.Graphics]::FromImage($b);$dc=$g.GetHdc();[W]::PrintWindow($h,$dc,2)|Out-Null;$g.ReleaseHdc($dc);$b.Save("$t\${Tag}_$($e.T).png")}
  elseif($e.H){[W]::Half($h,$e.K,$e.H -eq 2)}
  else{[W]::Key($h,$e.K,150)}
}
$w=$Seconds-((Get-Date)-$t0).TotalSeconds; if($w -gt 0){Start-Sleep -Milliseconds ([int]($w*1000))}
$p.Refresh()
if(-not $p.HasExited){ python -I "$env:USERPROFILE\n64-recomp-dc-kit\scripts\read_console.py" $p.Id "$t\$Tag.log"
  $p.CloseMainWindow()|Out-Null; Start-Sleep 3; $p.Refresh(); if(-not $p.HasExited){$p.Kill()} }
