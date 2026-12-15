param(
    [Parameter(Mandatory=$true)]
    [string]$TargetPath
)

$files = if (Test-Path $TargetPath -PathType Container) {
    Get-ChildItem -Path $TargetPath -Filter "*.dng" | Sort-Object Name
} else {
    @(Get-Item $TargetPath)
}

$tagNames = @{
  254="NewSubfileType"; 256="ImageWidth"; 257="ImageLength"; 258="BitsPerSample"; 259="Compression";
  262="PhotometricInterpretation"; 271="Make"; 272="Model"; 274="Orientation"; 277="SamplesPerPixel";
  284="PlanarConfiguration"; 305="Software"; 330="SubIFDs"; 33421="CFARepeatPatternDim"; 33422="CFAPattern";
  34665="ExifIFD"; 50706="DNGVersion"; 50712="LinearizationTable"; 50714="BlackLevel"; 50717="WhiteLevel";
  50721="ColorMatrix1"; 50722="ColorMatrix2"; 50723="CameraCalibration1"; 50724="CameraCalibration2";
  50728="AsShotNeutral"; 50778="CalibrationIlluminant1"; 50779="CalibrationIlluminant2";
  50829="ActiveArea"; 50936="ProfileName"; 50964="ForwardMatrix1"; 50965="ForwardMatrix2";
  51008="OpcodeList1"; 51009="OpcodeList2"; 51022="OpcodeList3";
  322="TileWidth"; 323="TileLength"; 324="TileOffsets"; 325="TileByteCounts"; 273="StripOffsets"; 279="StripByteCounts"
}

foreach ($file in $files) {
    $fs = [System.IO.File]::OpenRead($file.FullName)
    $br = New-Object System.IO.BinaryReader($fs)
    try {
        $bom = [System.Text.Encoding]::ASCII.GetString($br.ReadBytes(2))
        $le = ($bom -eq "II")
        function ReadU16([byte[]]$b, [int]$o) { if ($le) { [BitConverter]::ToUInt16($b, $o) } else { [uint16](($b[$o] -shl 8) -bor $b[$o+1]) } }
        function ReadU32([byte[]]$b, [int]$o) { if ($le) { [BitConverter]::ToUInt32($b, $o) } else { [uint32](($b[$o] -shl 24) -bor ($b[$o+1] -shl 16) -bor ($b[$o+2] -shl 8) -bor $b[$o+3]) } }
        function ReadI32([byte[]]$b, [int]$o) { [BitConverter]::ToInt32([BitConverter]::GetBytes((ReadU32 $b $o)), 0) }
        function BE32([byte[]]$b, [int]$o) { [uint32](($b[$o] -shl 24) -bor ($b[$o+1] -shl 16) -bor ($b[$o+2] -shl 8) -bor $b[$o+3]) }
        function BE64D([byte[]]$b, [int]$o) { $r = $b[$o..($o+7)]; [Array]::Reverse($r); [BitConverter]::ToDouble($r, 0) }
        function BE32F([byte[]]$b, [int]$o) { $r = $b[$o..($o+3)]; [Array]::Reverse($r); [BitConverter]::ToSingle($r, 0) }

        $magic = ReadU16 ($br.ReadBytes(2)) 0
        $ifd0 = ReadU32 ($br.ReadBytes(4)) 0
        Write-Output "=== $($file.Name) (BOM=$bom, Magic=$magic, Size=$($fs.Length)) ==="

        function DumpIFD([uint32]$offset, [string]$label) {
            $fs.Seek($offset, 'Begin') | Out-Null
            $count = ReadU16 ($br.ReadBytes(2)) 0
            Write-Output "  [$label @ $offset, $count tags]"
            $entries = $br.ReadBytes($count * 12)
            $subIfds = @()
            for ($i = 0; $i -lt $count; $i++) {
                $off = $i * 12
                $tag = ReadU16 $entries $off
                $type = ReadU16 $entries ($off + 2)
                $cnt = ReadU32 $entries ($off + 4)
                $valOff = ReadU32 $entries ($off + 8)
                if (-not $tagNames.ContainsKey([int]$tag)) { continue }
                $name = $tagNames[[int]$tag]
                $valStr = ""
                if ($type -eq 2) {
                    if ($cnt -le 4) { $valStr = [System.Text.Encoding]::ASCII.GetString($entries, $off + 8, $cnt).TrimEnd([char]0) }
                    else { $fs.Seek($valOff, 'Begin') | Out-Null; $valStr = [System.Text.Encoding]::ASCII.GetString($br.ReadBytes([Math]::Min($cnt, 80))).TrimEnd([char]0) }
                } elseif ($tag -eq 330) {
                    if ($cnt -eq 1) { $subIfds += $valOff; $valStr = "$valOff" }
                    else {
                        $fs.Seek($valOff, 'Begin') | Out-Null; $sb = $br.ReadBytes($cnt * 4)
                        $arr = @(); for ($k = 0; $k -lt $cnt; $k++) { $v = ReadU32 $sb ($k * 4); $subIfds += $v; $arr += $v }
                        $valStr = $arr -join ", "
                    }
                } elseif ($tag -in 51008, 51009, 51022) {
                    $fs.Seek($valOff, 'Begin') | Out-Null
                    $ob = $br.ReadBytes($cnt)
                    $opCnt = BE32 $ob 0
                    $valStr = "totalBytes=$cnt, opCount=$opCnt"
                    Write-Output ("    {0,-24} ({1}): {2}" -f $name, $tag, $valStr)
                    $pos = 4
                    for ($k = 0; $k -lt $opCnt -and ($pos + 16) -le $ob.Length; $k++) {
                        $opId = BE32 $ob $pos
                        $opSize = BE32 $ob ($pos + 12)
                        $p = $pos + 16
                        if ($opId -eq 9 -and ($p + 76) -le $ob.Length) {
                            $top = BE32 $ob $p; $left = BE32 $ob ($p+4); $bot = BE32 $ob ($p+8); $right = BE32 $ob ($p+12)
                            $plane = BE32 $ob ($p+16); $planes = BE32 $ob ($p+20); $rp = BE32 $ob ($p+24); $cp = BE32 $ob ($p+28)
                            $mv = BE32 $ob ($p+32); $mh = BE32 $ob ($p+36); $mp = BE32 $ob ($p+72)
                            $gains = @()
                            $nGains = [Math]::Min($mv * $mh * $mp, 8)
                            for ($g = 0; $g -lt $nGains; $g++) { $gains += [Math]::Round((BE32F $ob ($p + 76 + $g * 4)), 4) }
                            Write-Output "      Op[$k] GainMap rect=($top,$left,$bot,$right) plane=$plane/$planes pitch=($rp,$cp) grid=${mv}x${mh}x${mp} sampleGains=[$($gains -join ', ')]"
                        } else {
                            Write-Output "      Op[$k] id=$opId bytes=$opSize"
                        }
                        $pos += 16 + $opSize
                    }
                    continue
                } elseif ($type -in 3, 4 -and $cnt -eq 1) {
                    $valStr = if ($type -eq 3) { "$(ReadU16 $entries ($off+8))" } else { "$valOff" }
                } elseif ($type -in 1, 3, 4 -and $cnt -le 12) {
                    $es = if ($type -eq 1) {1} elseif ($type -eq 3) {2} else {4}
                    $bytes = if (($cnt * $es) -le 4) { $entries[($off+8)..($off+11)] } else { $fs.Seek($valOff, 'Begin') | Out-Null; $br.ReadBytes($cnt * $es) }
                    $vals = @()
                    for ($k = 0; $k -lt $cnt; $k++) {
                        if ($type -eq 1) { $vals += $bytes[$k] }
                        elseif ($type -eq 3) { $vals += ReadU16 $bytes ($k * 2) }
                        else { $vals += ReadU32 $bytes ($k * 4) }
                    }
                    $valStr = $vals -join ", "
                } elseif ($type -in 5, 10 -and $cnt -le 9) {
                    $fs.Seek($valOff, 'Begin') | Out-Null; $bytes = $br.ReadBytes($cnt * 8)
                    $vals = @()
                    for ($k = 0; $k -lt $cnt; $k++) {
                        $n = if ($type -eq 10) { ReadI32 $bytes ($k * 8) } else { ReadU32 $bytes ($k * 8) }
                        $d = if ($type -eq 10) { ReadI32 $bytes ($k * 8 + 4) } else { ReadU32 $bytes ($k * 8 + 4) }
                        $vals += if ($d -ne 0) { [Math]::Round($n / [double]$d, 4) } else { "$n/$d" }
                    }
                    $valStr = $vals -join ", "
                } else {
                    $valStr = "type=$type count=$cnt offset=$valOff"
                }
                Write-Output ("    {0,-24} ({1}): {2}" -f $name, $tag, $valStr)
            }
            $idx = 0
            foreach ($s in $subIfds) { DumpIFD $s "$label.SubIFD$idx"; $idx++ }
        }
        DumpIFD $ifd0 "IFD0"
    } finally {
        $fs.Close()
    }
}
