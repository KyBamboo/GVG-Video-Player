# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
# Scripted playback tests for GVG Player.
#
#   powershell -ExecutionPolicy Bypass -File tests\run_tests.ps1 [-Only name,name] [-HevcFile clip.mp4] [-Mp3File song.mp3]
#       [-OpusFile voice.opus] [-VorbisFile sound.ogg] [-WebmFile clip.webm] [-Vp8File clip.webm] [-Vp9File clip.webm]
#       [-Ac3File sound.eac3] [-Mpeg2File film.mpg] [-Wma1File sound.wma] [-Quiet]
#
# Generates test clips with build\mktestvid.exe (first run only), plays each
# scenario with --quit-after/--shot, and checks the log. Screenshots land in
# build\test-output\<name>.png for eyeballing: every frame of the test clips
# has its own timestamp burned in.
#
# The generated clips are H.264, AAC, FLAC, stereo AC-3 and WMA, so they
# exercise our H.264 decoders (GPU and, with --no-hwdec, software) and our
# AAC, FLAC, AC-3 and WMA decoders (WMA at 128 kbit/s, at 32 kbit/s with
# noise coding, and at 16 kHz with LSP exponents; WMA Pro in stereo, in 5.1
# at 24 bits and at 96 kHz; WMA Lossless in stereo at 16 and 24 bits and in
# 5.1; WMA Voice at 8 kHz (8 and 5 kbit/s, the latter with its AW frames),
# 11.025, 16 and 22.05 kHz); one is an MPEG-2 program
# stream (H.264 and AAC in it)
# from Windows' own muxer, for our program stream reader. Where the GPU has an HEVC encoder, a Main 10 clip also
# exercises our 10-bit HEVC decoders (GPU and software). Windows has no
# software HEVC encoder, so 8-bit HEVC is only tested when -HevcFile points
# at a real HEVC MP4; likewise our MP3 decoder with
# -Mp3File (Windows' MP3 encoder can't be used to write a test file here),
# and our Ogg Opus and Vorbis decoders with -OpusFile and -VorbisFile
# (Windows has no encoder for either), WebM audio with -WebmFile, our VP8
# decoder with -Vp8File and our VP9 GPU path with -Vp9File
# (tests\opusgen\vpx.html makes VP8 and VP9 WebM files). -Ac3File takes a
# raw .ac3/.eac3 file or a Matroska or MP4 one with such a track, for 5.1
# and E-AC-3 (Windows' Dolby encoder only writes stereo AC-3 here).
# -Mpeg2File takes an MPEG-1/2 video file (.mpg, .m2v, .ts): Windows' MPEG-2
# encoder isn't available to write one. -Wma1File takes a WMA 1 (.wma, .asf)
# file: Windows can decode WMA 1 but no longer encode it.
#
# With Python, tests\heaac_clips.py writes HE-AAC (SBR) and HE-AAC v2
# (parametric stereo) clips, implicitly signalled, for our SBR and PS decoders,
# and one signalling downsampled SBR (at the core rate).
# The H.264 clip is also remuxed into Matroska twice by
# tests\mp42mkv.py: with laced audio, Block groups and an index, and as a
# live recording (unknown sizes, no index, no frame rate) to seek in; and
# into MPEG transport streams by tests\mp42ts.py: H.264 with AAC (.ts), with
# AC-3 in 192-byte Blu-ray packets (.m2ts), and Main 10 HEVC. And
# tests\tagged_audio.py makes music tagged in every format GVG reads tags
# from, for the audio-only screen (cover, title, visualiser).
#
# -Quiet plays everything at volume 0 (the audio path runs all the same).
param([string[]]$Only, [string]$HevcFile, [string]$Mp3File, [string]$OpusFile, [string]$VorbisFile, [string]$WebmFile,
      [string]$Vp8File, [string]$Vp9File, [string]$Ac3File, [string]$Mpeg2File, [string]$Wma1File, [switch]$Quiet)

$root = Split-Path $PSScriptRoot -Parent
$exe = Join-Path $root 'build\gvg.exe'
$gen = Join-Path $root 'build\mktestvid.exe'
$media = Join-Path $root 'build\testmedia'
$out = Join-Path $root 'build\test-output'
if (-not (Test-Path $exe) -or -not (Test-Path $gen)) { throw "build first (build.bat)" }
New-Item -ItemType Directory -Force $media, $out | Out-Null

$clips = @{
    'av.mp4'     = @('--seconds', '12')
    'v60.mp4'    = @('--seconds', '6', '--fps', '60', '--no-audio')
    'audio.m4a'  = @('--seconds', '5', '--no-video')
    'audio.flac' = @('--seconds', '8', '--flac')
    'ac3.mp4'    = @('--seconds', '8', '--ac3')
    'mfps.mpg'   = @('--seconds', '8', '--mpg', '--profile', 'high', '--bframes', '2')
    'bf.mp4'     = @('--seconds', '8', '--profile', 'high', '--bframes', '2')
    'winfrag.mp4' = @('--seconds', '8', '--profile', 'high', '--bframes', '2', '--fragmented')
    'audio.wma'  = @('--seconds', '8', '--wma', '--rate', '44100', '--kbps', '128')
    'low.wma'    = @('--seconds', '8', '--wma', '--rate', '44100', '--kbps', '32')
    'lsp.wma'    = @('--seconds', '8', '--wma', '--rate', '16000', '--kbps', '16')
    'pro.wma'    = @('--seconds', '8', '--wmapro', '--rate', '44100', '--kbps', '128')
    'pro51.wma'  = @('--seconds', '8', '--wmapro', '--rate', '48000', '--channels', '6', '--bits', '24', '--kbps', '640')
    'pro96.wma'  = @('--seconds', '8', '--wmapro', '--rate', '96000', '--bits', '24', '--kbps', '384')
    'prolbr.wma' = @('--seconds', '8', '--wmapro', '--lbr', '--rate', '44100', '--kbps', '64')
    'prolbr48.wma' = @('--seconds', '8', '--wmapro', '--lbr', '--rate', '48000', '--kbps', '48')
    'prolbr32.wma' = @('--seconds', '8', '--wmapro', '--lbr', '--rate', '32000', '--kbps', '32')
    'll.wma'     = @('--seconds', '8', '--wmalossless', '--rate', '44100')
    'll24.wma'   = @('--seconds', '8', '--wmalossless', '--rate', '48000', '--bits', '24')
    'll51.wma'   = @('--seconds', '8', '--wmalossless', '--rate', '48000', '--channels', '6', '--bits', '24')
    'voice8.wma'  = @('--seconds', '8', '--wmavoice', '--rate', '8000', '--channels', '1', '--kbps', '8')
    'voice5.wma'  = @('--seconds', '8', '--wmavoice', '--rate', '8000', '--channels', '1', '--kbps', '5')
    'voice11.wma' = @('--seconds', '8', '--wmavoice', '--rate', '11025', '--channels', '1', '--kbps', '10')
    'voice16.wma' = @('--seconds', '8', '--wmavoice', '--rate', '16000', '--channels', '1', '--kbps', '16')
    'voice22.wma' = @('--seconds', '8', '--wmavoice', '--rate', '22050', '--channels', '1', '--kbps', '20')
    'wmv9.wmv'    = @('--seconds', '8', '--wmv')
    'wmv9b.wmv'   = @('--seconds', '8', '--wmv', '--bframes', '2')
    'vc1.wmv'     = @('--seconds', '8', '--wvc1')
    'vc1b.wmv'    = @('--seconds', '8', '--wvc1', '--bframes', '2')
    'wmv8.wmv'    = @('--seconds', '6', '--wmv8')
}
foreach ($c in $clips.Keys) {
    $path = Join-Path $media $c
    if (-not (Test-Path $path)) {
        Write-Host "generating $c ..."
        & $gen $path @($clips[$c]) 2>$null
        if ($LASTEXITCODE -ne 0) { throw "mktestvid failed for $c" }
    }
}
# Main 10 HEVC needs the GPU's HEVC encoder: without one, its scenarios are left out.
$hevc10 = Join-Path $media 'hevc10.mp4'
if (-not (Test-Path $hevc10)) {
    Write-Host "generating hevc10.mp4 ..."
    & $gen $hevc10 --seconds 8 --main10 2>$null
    if ($LASTEXITCODE -ne 0) { Remove-Item $hevc10 -ErrorAction SilentlyContinue; Write-Host "no HEVC encoder: Main 10 scenarios skipped" }
}
# the py launcher first: "python" can be the Store's stub that only offers to install Python
$python = Get-Command py -ErrorAction SilentlyContinue
if (-not $python) { $python = Get-Command python -ErrorAction SilentlyContinue }
$remuxes = @{
    'av.mkv'   = @('--lacing', 'xiph', '--groups')
    'chap.mkv' = @('--chapters')
    'live.mkv' = @('--live', '--lacing', 'ebml', '--no-default-duration')
}
foreach ($c in $remuxes.Keys) {
    $path = Join-Path $media $c
    if ($python -and -not (Test-Path $path)) {
        Write-Host "remuxing $c ..."
        & $python.Source (Join-Path $PSScriptRoot 'mp42mkv.py') "$media\av.mp4" $path @($remuxes[$c]) | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "mp42mkv failed for $c" }
    }
}
$tsremuxes = @{
    'av.ts'     = @("$media\av.mp4")
    'ac3.m2ts'  = @("$media\ac3.mp4", '--m2ts')
    'hevc10.ts' = @($hevc10)
}
foreach ($c in $tsremuxes.Keys) {
    $path = Join-Path $media $c
    if ($python -and -not (Test-Path $path) -and (Test-Path $tsremuxes[$c][0])) {
        Write-Host "remuxing $c ..."
        & $python.Source (Join-Path $PSScriptRoot 'mp42ts.py') $tsremuxes[$c][0] $path @($tsremuxes[$c] | Select-Object -Skip 1) | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "mp42ts failed for $c" }
    }
}
# FLV (tests\mp42flv.py; tests\flv_check.py checks them frame by frame): H.264 and AAC with onMetaData's keyframe
# index, the same without onMetaData (seeking by halving the file), and HEVC Main 10 as FLV's codec 12.
$flvdir = Join-Path $media 'flv'
$flvs = @{
    'av.flv'        = @('--video', "$media\av.mp4", '--audio', "$media\av.mp4")
    'av_nometa.flv' = @('--video', "$media\av.mp4", '--audio', "$media\av.mp4", '--no-meta')
    'hevc10.flv'    = @('--video', $hevc10, '--audio', $hevc10)
}
foreach ($c in $flvs.Keys) {
    $path = Join-Path $flvdir $c
    if ($python -and -not (Test-Path $path) -and (Test-Path $flvs[$c][1])) {
        Write-Host "remuxing $c ..."
        New-Item -ItemType Directory -Force $flvdir | Out-Null
        & $python.Source (Join-Path $PSScriptRoot 'mp42flv.py') $path @($flvs[$c]) | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "mp42flv failed for $c" }
    }
}
# Theora in Ogg (tests\theora_check.py: clips from tests\theora_enc.py, each checked against the encoder's own
# reconstruction as it is written).
$theoradir = Join-Path $media 'theora'
if ($python -and -not (Test-Path "$theoradir\yuv420.ogv")) {
    Write-Host "writing Theora clips ..."
    & $python.Source (Join-Path $PSScriptRoot 'theora_check.py') $theoradir | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "theora_check.py failed" }
}
# Chained Ogg files (tests\ogg_chain_check.py: Opus links of random CELT frames, a minimal Vorbis link at 44.1 kHz,
# and two of the Theora clips one after another, each chain checked against its parts as it is written).
$oggchaindir = Join-Path $media 'oggchain'
if ($python -and (Test-Path "$theoradir\odd.ogv") -and -not (Test-Path "$oggchaindir\chain_theora.ogv")) {
    Write-Host "writing chained Ogg files ..."
    & $python.Source (Join-Path $PSScriptRoot 'ogg_chain_check.py') $oggchaindir | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "ogg_chain_check.py failed" }
}
# Microsoft MPEG-4 v3 (DivX 3) in AVI and Matroska (tests\mp43_check.py: clips from tools\mp43probe's models, each
# checked against the model's pictures as it is written).
$mp43dir = Join-Path $media 'mp43'
if ($python -and -not (Test-Path "$mp43dir\div3.avi")) {
    Write-Host "writing MPEG-4 v3 clips ..."
    & $python.Source (Join-Path $PSScriptRoot 'mp43_check.py') $mp43dir | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "mp43_check.py failed" }
}
# Its v2 and v1 likewise (tests\msmpeg4_v12_check.py, from tools\mp42probe's models).
$mp42dir = Join-Path $media 'mp42'
if ($python -and -not (Test-Path "$mp42dir\mpg4.mkv")) {
    Write-Host "writing MPEG-4 v2 and v1 clips ..."
    & $python.Source (Join-Path $PSScriptRoot 'msmpeg4_v12_check.py') $mp42dir | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "msmpeg4_v12_check.py failed" }
}
# H.263 in 3GP, MP4, AVI and Matroska, and Sorenson H.263 in FLV (tests\h263_check.py: clips from tests\h263_enc.py,
# each checked against the encoder's own reconstruction as it is written).
$h263dir = Join-Path $media 'h263'
if ($python -and -not (Test-Path "$h263dir\sorenson.flv")) {
    Write-Host "writing H.263 clips ..."
    & $python.Source (Join-Path $PSScriptRoot 'h263_check.py') $h263dir | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "h263_check.py failed" }
}
# DV in raw .dv, AVI (types 1 and 2), QuickTime and Matroska, and damaged DV files (tests\dv_check.py: random frames
# from tools\dvprobe's model encoder, each clip checked against the model's pictures as it is written).
$dvdir = Join-Path $media 'dv'
if ($python -and -not (Test-Path "$dvdir\mixed.avi")) {
    Write-Host "writing DV clips ..."
    & $python.Source (Join-Path $PSScriptRoot 'dv_check.py') $dvdir | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "dv_check.py failed" }
}
# Motion JPEG in AVI (tests\mjpeg_clips.py, frames from tests\jpeg_enc.py): 4:2:0, the same without Huffman tables,
# and interlaced as two fields a chunk.
$mjpegdir = Join-Path $media 'mjpeg'
if ($python -and -not (Test-Path "$mjpegdir\mjpeg_fields.avi")) {
    Write-Host "writing Motion JPEG clips ..."
    & $python.Source (Join-Path $PSScriptRoot 'mjpeg_clips.py') $mjpegdir 20 | Out-Null
}

# Tagged audio for the audio-only screen: every tag format, with covers
# (tests\tagged_audio.py; mktestvid encodes its synthesised music).
$tagged = Join-Path $media 'tagged'
if ($python -and -not (Test-Path "$tagged\music_tagged.flac")) {
    Write-Host "making tagged audio ..."
    $script = Join-Path $PSScriptRoot 'tagged_audio.py'
    & $python.Source $script synth $tagged
    & $gen "$tagged\music.m4a" --no-video --audio-input "$tagged\music.wav" 2>$null
    & $gen "$tagged\music.flac" --flac --audio-input "$tagged\music.wav" 2>$null
    & $python.Source $script tag $tagged
    if ($LASTEXITCODE -ne 0) { throw "tagged_audio.py failed" }
}
# Uncompressed audio in each kind of file (tools\pcmprobe\clips.py), and LPCM alongside video.
$pcmclips = Join-Path $media 'pcm'
if ($python -and -not (Test-Path "$pcmclips\dvdv.vob") -and (Test-Path "$media\mfps.mpg")) {
    Write-Host "making PCM clips ..."
    & $python.Source (Join-Path $root 'tools\pcmprobe\clips.py') $pcmclips "$media\mfps.mpg"
    if ($LASTEXITCODE -ne 0) { throw "clips.py failed" }
    & $python.Source (Join-Path $PSScriptRoot 'mp42ts.py') "$media\av.mp4" "$pcmclips\bdv.m2ts" --m2ts --lpcm | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "mp42ts failed for bdv.m2ts" }
}
# DTS (tools\dtsprobe\clips.py: a small encoder), alone and alongside video.
$dtsclips = Join-Path $media 'dts'
if ($python -and -not (Test-Path "$dtsclips\dtsv.m2ts") -and (Test-Path "$media\mfps.mpg")) {
    Write-Host "making DTS clips ..."
    & $python.Source (Join-Path $root 'tools\dtsprobe\clips.py') $dtsclips "$media\mfps.mpg"
    if ($LASTEXITCODE -ne 0) { throw "dts clips failed" }
    & $python.Source (Join-Path $PSScriptRoot 'mp42ts.py') "$media\av.mp4" "$dtsclips\dtsv.m2ts" --m2ts --dts "$dtsclips\dts51.dts" | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "mp42ts failed for dtsv.m2ts" }
}
# A DVD-Video folder (tests\mkdvd.py): two titles in two title sets, cells across VOB files, a clock that starts
# again, LPCM and DTS sub-streams with languages, a damaged IFO with its backup.
$dvddir = Join-Path $media 'dvd'
if ($python -and -not (Test-Path "$dvddir\VIDEO_TS\VIDEO_TS.IFO") -and (Test-Path "$pcmclips\dvdv.vob") -and (Test-Path "$dtsclips\dtsv.vob")) {
    Write-Host "making a DVD-Video folder ..."
    & $python.Source (Join-Path $PSScriptRoot 'mkdvd.py') $dvddir "$pcmclips\dvdv.vob" "$dtsclips\dtsv.vob" | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "mkdvd.py failed" }
}
# Picture subtitles (tests\picsubs.py): VobSub .idx/.sub and PGS .sup files, both in Matroska (the VobSub track
# zlib-compressed), and PGS in an .m2ts.
$picsubs = Join-Path $media 'picsubs'
if ($python -and -not (Test-Path "$picsubs\pgs.m2ts")) {
    Write-Host "making picture subtitles ..."
    & $python.Source (Join-Path $PSScriptRoot 'picsubs.py') $picsubs | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "picsubs.py failed" }
    & $python.Source (Join-Path $PSScriptRoot 'mktracks.py') "$picsubs\picsubs.mkv" "$media\av.mp4" --audio "$media\av.mp4:en" --sub "$picsubs\vobsub.idx:en:VobSub:z" --sub "$picsubs\pgs.sup:en:PGS" | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "mktracks.py failed for picsubs.mkv" }
    & $python.Source (Join-Path $PSScriptRoot 'mp42ts.py') "$media\av.mp4" "$picsubs\pgs.m2ts" --m2ts --pgs "$picsubs\pgs.sup" | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "mp42ts failed for pgs.m2ts" }
}
# AVI (tests\mp42avi.py): each kind of index, B-frames, empty chunks, sound cut anywhere.
$aviclips = Join-Path $media 'avi'
if ($python -and -not (Test-Path "$aviclips\dts.avi") -and (Test-Path "$dtsclips\dts51.dts")) {
    Write-Host "making AVI clips ..."
    New-Item -ItemType Directory -Force $aviclips | Out-Null
    $avis = [ordered]@{
        'av.avi'    = @("$media\av.mp4")
        'bf.avi'    = @("$media\bf.mp4")
        'odml.avi'  = @("$media\av.mp4", '--index', 'opendml', '--piece', '1000000')
        'noidx.avi' = @("$media\av.mp4", '--index', 'none')
        'empty.avi' = @("$media\av.mp4", '--empty', '30')
        'ac3.avi'   = @("$media\ac3.mp4", '--audio-chunk', '4096')
        'pcm.avi'   = @("$media\av.mp4", '--pcm')
        'dts.avi'   = @("$media\av.mp4", '--audio-raw', "$dtsclips\dts51.dts", '0x2001', '48000', '6', '512')
    }
    foreach ($c in $avis.Keys) {
        $from = $avis[$c][0]
        & $python.Source (Join-Path $PSScriptRoot 'mp42avi.py') $from "$aviclips\$c" @($avis[$c] | Select-Object -Skip 1) | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "mp42avi failed for $c" }
    }
}
# Fragmented MP4 (tests\mp42frag.py; tests\frag_check.py compares each form's packets with its source's).
$fragclips = Join-Path $media 'frag'
if ($python -and -not (Test-Path "$fragclips\pcm.mp4") -and (Test-Path "$pcmclips\i16.mov")) {
    Write-Host "making fragmented MP4 clips ..."
    New-Item -ItemType Directory -Force $fragclips | Out-Null
    $frags = [ordered]@{
        'av.mp4'   = @("$media\av.mp4")
        'bf.mp4'   = @("$media\bf.mp4", '--negative', '--base', 'legacy', '--runs', '3', '--interleave')
        'from.mp4' = @("$media\av.mp4", '--from', '3600', '--extras', '--seconds', '0.5')
        'pcm.mp4'  = @("$pcmclips\i16.mov", '--pcm-frames', '1')
    }
    foreach ($c in $frags.Keys) {
        $from = $frags[$c][0]
        & $python.Source (Join-Path $PSScriptRoot 'mp42frag.py') $from "$fragclips\$c" @($frags[$c] | Select-Object -Skip 1) | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "mp42frag failed for $c" }
    }
}
# Several audio and subtitle tracks (tests\mktracks.py): Matroska with AAC and AC-3, SRT, ASS and WebVTT;
# MP4 with the same sound, timed text and WebVTT; and a copy of av.mp4 with subtitle files beside it.
$trackclips = Join-Path $media 'tracks'
$subdir = Join-Path $PSScriptRoot 'subs'
if ($python -and -not (Test-Path "$trackclips\auto.ass")) {
    Write-Host "making clips with several tracks ..."
    New-Item -ItemType Directory -Force $trackclips | Out-Null
    & $python.Source (Join-Path $PSScriptRoot 'mktracks.py') "$trackclips\tracks.mkv" "$media\av.mp4" --audio "$media\av.mp4:eng:Main" `
        --audio "$media\ac3.mp4:ger:Kommentar:n" --sub "$subdir\basic.srt:eng:Plain:n" --sub "$subdir\styled.ass:eng:Styled" `
        --sub "$subdir\basic.vtt:fre:VTT:n" | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "mktracks failed for tracks.mkv" }
    & $python.Source (Join-Path $PSScriptRoot 'mktracks.py') "$trackclips\tracks.mp4" "$media\av.mp4" --audio "$media\av.mp4:eng" `
        --audio "$media\ac3.mp4:ger" --sub "$subdir\basic.srt:eng" --sub "$subdir\basic.vtt:fre::n" | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "mktracks failed for tracks.mp4" }
    Copy-Item "$media\av.mp4" "$trackclips\auto.mp4"
    Copy-Item "$subdir\basic.srt" "$trackclips\auto.en.srt"
    Copy-Item "$subdir\styled.ass" "$trackclips\auto.ass"
}

# HE-AAC v1 and v2 (tests\heaac_clips.py: that music through tools\aacprobe's
# plain encoder, as Windows' AAC encoder writes AAC-LC only), and downsampled SBR.
if ($python -and -not (Test-Path "$media\heaacds.m4a")) {
    Write-Host "making HE-AAC clips ..."
    & $python.Source (Join-Path $PSScriptRoot 'heaac_clips.py') $media | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "heaac_clips.py failed" }
}

# MPEG-4 Part 2 (tools\mp4vprobe\clips.py: av.mp4's first frames, small, encoded on top of the decoder's
# models; Windows has no encoder for it) in AVI (as Xvid writes it, and packed as DivX does), MP4, Matroska (its own
# way, and as AVI's video goes there) and MPEG-TS; and streams using data partitioning, interlacing and GMC.
# tests\mpeg4_check.py compares every frame of each with what the models say.
$mp4vclips = Join-Path $media 'mpeg4'
if ($python -and -not (Test-Path "$mp4vclips\gmc.mkv")) {
    Write-Host "making MPEG-4 Part 2 clips (a few minutes) ..."
    & $python.Source (Join-Path $root 'tools\mp4vprobe\clips.py') $mp4vclips "$media\av.mp4" | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "clips.py failed for MPEG-4 Part 2" }
}

# name = args, then strings the log must contain
$scenarios = [ordered]@{
    'subsrt'     = @{ args = @('--quit-after', '5', '--shot', '4.5', '{shot}', '--sub', "$subdir\basic.srt", "$media\av.mp4"); expect = @('subs: SRT file, 6 events', 'subs: 1 on screen') }
    'subass'     = @{ args = @('--quit-after', '5.5', '--shot', '5', '{shot}', '--sub', "$subdir\styled.ass", "$media\av.mp4"); expect = @('subs: ASS file, 9 events, 3 styles, PlayRes 1280x720', 'subs: 3 on screen') }
    'subvtt'     = @{ args = @('--quit-after', '4', '--shot', '3.5', '{shot}', '--sub', "$subdir\basic.vtt", "$media\av.mp4"); expect = @('subs: WebVTT file, 3 events', 'subs: 1 on screen') }
    'submkv'     = @{ args = @('--quit-after', '3', '--shot', '2.5', '{shot}', "$trackclips\tracks.mkv"); expect = @('subs: 3 tracks in the file', 'subs: track 2, ASS in Matroska, 3 styles, PlayRes 1280x720', 'subs: 3 on screen', 'audio via GVG AAC (track 1)') }
    'submkvsrt'  = @{ args = @('--quit-after', '8', '--shot', '7.5', '{shot}', '--sub-track', '1', "$trackclips\tracks.mkv"); expect = @('subs: track 1, SRT in Matroska', 'subs: 2 on screen') }
    'submkvseek' = @{ args = @('--start', '9.5', '--quit-after', '2', '--shot', '1.5', '{shot}', "$trackclips\tracks.mkv"); expect = @('subs: track 2, ASS in Matroska', 'subs: 3 on screen at 9.5') }
    'submp4'     = @{ args = @('--quit-after', '4', '--shot', '3.5', '{shot}', "$trackclips\tracks.mp4"); expect = @('subs: 2 tracks in the file', 'subs: track 1, Timed Text in MP4', 'subs: 1 on screen') }
    'submp4vtt'  = @{ args = @('--quit-after', '4', '--shot', '3.5', '{shot}', '--sub-track', '2', "$trackclips\tracks.mp4"); expect = @('subs: track 2, WebVTT in MP4', 'subs: 1 on screen') }
    'subauto'    = @{ args = @('--quit-after', '2', '--shot', '1.5', '{shot}', "$trackclips\auto.mp4"); expect = @('subs: 0 tracks in the file, 2 files beside it', 'subs: ASS file, 9 events') }
    'audiotrack' = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', '--audio-track', '2', "$trackclips\tracks.mkv"); expect = @('audio via GVG AC-3 (track 2)', 'frames shown') }
    'audioswitch' = @{ args = @('--quit-after', '4', '--shot', '3.5', '{shot}', '--cycle-audio', '1.5', "$trackclips\tracks.mkv"); expect = @('audio via GVG AAC (track 1)', 'audio: now track 2, AC-3', 'frames shown') }
    'audiotrackmp4' = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', '--audio-track', '2', "$trackclips\tracks.mp4"); expect = @('audio via GVG AC-3 (track 2)', 'frames shown') }
    'gpu'      = @{ args = @('--quit-after', '4', '--shot', '2', '{shot}', "$media\av.mp4"); expect = @('video via GVG H.264 (D3D11)', 'audio via GVG AAC', 'frames shown') }
    'cpu'      = @{ args = @('--no-hwdec', '--quit-after', '4', '--shot', '2', '{shot}', "$media\av.mp4"); expect = @('video via GVG H.264 (software)', 'audio via GVG AAC', 'frames shown') }
    'cpuseek'  = @{ args = @('--no-hwdec', '--start', '7.5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$media\av.mp4"); expect = @('video via GVG H.264 (software)', 'audio via GVG AAC', 'frames shown') }
    'seek'     = @{ args = @('--start', '7.5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$media\av.mp4"); expect = @('frames shown') }
    'end'      = @{ args = @('--start', '10.5', '--quit-after', '3.5', '--shot', '3', '{shot}', "$media\av.mp4"); expect = @('frames shown') }
    'v60'      = @{ args = @('--quit-after', '4', '--shot', '2', '{shot}', "$media\v60.mp4"); expect = @('audio none', 'frames shown') }
    'repeat'   = @{ args = @('--repeat', '--start', '4.5', '--quit-after', '3.5', '--shot', '3', '{shot}', "$media\v60.mp4"); expect = @('repeat', 'frames shown') }
    'audio'    = @{ args = @('--quit-after', '3', '--shot', '1', '{shot}', "$media\audio.m4a"); expect = @('video none', 'audio via GVG AAC') }
    'flac'     = @{ args = @('--quit-after', '3', '--shot', '1', '{shot}', "$media\audio.flac"); expect = @('video none', 'audio via GVG FLAC') }
    'flacseek' = @{ args = @('--start', '5.5', '--quit-after', '2', '--shot', '1', '{shot}', "$media\audio.flac"); expect = @('video none', 'audio via GVG FLAC') }
    'ac3'      = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$media\ac3.mp4"); expect = @('video via GVG H.264 (D3D11)', 'audio via GVG AC-3', 'frames shown') }
    'ac3seek'  = @{ args = @('--start', '5.5', '--quit-after', '2', '--shot', '1', '{shot}', "$media\ac3.mp4"); expect = @('audio via GVG AC-3', 'frames shown') }
    'mpg'      = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$media\mfps.mpg"); expect = @('video via GVG H.264', 'MPEG-PS', 'audio via GVG AAC', 'frames shown') }
    'mpgseek'  = @{ args = @('--no-hwdec', '--start', '5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$media\mfps.mpg"); expect = @('video via GVG H.264 (software)', 'audio via GVG AAC', 'frames shown') }
    'wmv9'     = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$media\wmv9.wmv"); expect = @('video via GVG WMV 9', 'ASF', 'audio via GVG WMA', 'frames shown') }
    'wmv9b'    = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$media\wmv9b.wmv"); expect = @('video via GVG WMV 9', 'audio via GVG WMA', 'frames shown') }
    'wmv9seek' = @{ args = @('--start', '5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$media\wmv9b.wmv"); expect = @('video via GVG WMV 9', 'frames shown') }
    'vc1'      = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$media\vc1.wmv"); expect = @('video via GVG VC-1', 'ASF', 'audio via GVG WMA', 'frames shown') }
    'vc1b'     = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$media\vc1b.wmv"); expect = @('video via GVG VC-1', 'audio via GVG WMA', 'frames shown') }
    'vc1seek'  = @{ args = @('--start', '5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$media\vc1b.wmv"); expect = @('video via GVG VC-1', 'frames shown') }
    'wmv8'     = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$media\wmv8.wmv"); expect = @('video via GVG WMV 8 (software)', 'frames shown') }
    'wma'      = @{ args = @('--quit-after', '3', '--shot', '1', '{shot}', "$media\audio.wma"); expect = @('video none', 'ASF', 'audio via GVG WMA') }
    'wmaseek'  = @{ args = @('--start', '5.5', '--quit-after', '2', '--shot', '1', '{shot}', "$media\audio.wma"); expect = @('video none', 'audio via GVG WMA') }
    'wmanoise' = @{ args = @('--quit-after', '3', '--shot', '1', '{shot}', "$media\low.wma"); expect = @('video none', 'audio via GVG WMA') }
    'wmalsp'   = @{ args = @('--start', '3', '--quit-after', '3', '--shot', '1', '{shot}', "$media\lsp.wma"); expect = @('video none', 'audio via GVG WMA') }
    'wmapro'     = @{ args = @('--quit-after', '3', '--shot', '1', '{shot}', "$media\pro.wma"); expect = @('video none', 'audio via GVG WMA Pro') }
    'wmaproseek' = @{ args = @('--start', '5.5', '--quit-after', '2', '--shot', '1', '{shot}', "$media\pro.wma"); expect = @('audio via GVG WMA Pro') }
    'wmapro51'   = @{ args = @('--quit-after', '3', '--shot', '1', '{shot}', "$media\pro51.wma"); expect = @('audio via GVG WMA Pro', 'wma: WMA Pro, 48000 Hz, 6 channels, 24 bits') }
    'wmapro96'   = @{ args = @('--start', '2', '--quit-after', '3', '--shot', '1', '{shot}', "$media\pro96.wma"); expect = @('audio via GVG WMA Pro', 'wma: WMA Pro, 96000 Hz') }
    'wmaprolbr'  = @{ args = @('--quit-after', '3', '--shot', '1', '{shot}', "$media\prolbr.wma"); expect = @('audio via GVG WMA Pro', 'wma: WMA Pro, 44100 Hz, 2 channels, 16 bits, 64 kbit/s', 'low bit rate mode') }
    'wmaprolbrseek' = @{ args = @('--start', '5.5', '--quit-after', '2', '--shot', '1', '{shot}', "$media\prolbr48.wma"); expect = @('audio via GVG WMA Pro', 'wma: WMA Pro, 48000 Hz', 'low bit rate mode') }
    'wmaprolbr32' = @{ args = @('--quit-after', '3', '--shot', '1', '{shot}', "$media\prolbr32.wma"); expect = @('audio via GVG WMA Pro', 'wma: WMA Pro, 32000 Hz, 2 channels, 16 bits, 32 kbit/s', 'low bit rate mode') }
    'wmaprolbr32seek' = @{ args = @('--start', '5', '--quit-after', '2', '--shot', '1', '{shot}', "$media\prolbr32.wma"); expect = @('audio via GVG WMA Pro', 'wma: WMA Pro, 32000 Hz', 'low bit rate mode') }
    'wmall'      = @{ args = @('--quit-after', '3', '--shot', '1', '{shot}', "$media\ll.wma"); expect = @('video none', 'audio via GVG WMA Lossless', 'wma: WMA Lossless, 44100 Hz, 2 channels, 16 bits') }
    'wmallseek'  = @{ args = @('--start', '5.5', '--quit-after', '2', '--shot', '1', '{shot}', "$media\ll.wma"); expect = @('audio via GVG WMA Lossless') }
    'wmall24'    = @{ args = @('--start', '2', '--quit-after', '3', '--shot', '1', '{shot}', "$media\ll24.wma"); expect = @('audio via GVG WMA Lossless', 'wma: WMA Lossless, 48000 Hz, 2 channels, 24 bits') }
    'wmall51'    = @{ args = @('--quit-after', '3', '--shot', '1', '{shot}', "$media\ll51.wma"); expect = @('audio via GVG WMA Lossless', 'wma: WMA Lossless, 48000 Hz, 6 channels, 24 bits') }
    'voice'      = @{ args = @('--quit-after', '3', '--shot', '1', '{shot}', "$media\voice8.wma"); expect = @('video none', 'audio via GVG WMA Voice', 'wma: WMA Voice, 8000 Hz, 8000 bit/s') }
    'voiceseek'  = @{ args = @('--start', '5.5', '--quit-after', '2', '--shot', '1', '{shot}', "$media\voice8.wma"); expect = @('audio via GVG WMA Voice') }
    'voice5'     = @{ args = @('--quit-after', '3', '--shot', '1', '{shot}', "$media\voice5.wma"); expect = @('audio via GVG WMA Voice', 'wma: WMA Voice, 8000 Hz, 5000 bit/s') }
    'voice11'    = @{ args = @('--start', '2', '--quit-after', '3', '--shot', '1', '{shot}', "$media\voice11.wma"); expect = @('audio via GVG WMA Voice', 'wma: WMA Voice, 11025 Hz') }
    'voice16'    = @{ args = @('--quit-after', '3', '--shot', '1', '{shot}', "$media\voice16.wma"); expect = @('audio via GVG WMA Voice', 'wma: WMA Voice, 16000 Hz') }
    'voice22'    = @{ args = @('--start', '4', '--quit-after', '3', '--shot', '1', '{shot}', "$media\voice22.wma"); expect = @('audio via GVG WMA Voice', 'wma: WMA Voice, 22050 Hz') }
    'wav'      = @{ args = @('--quit-after', '2', '--shot', '1', '{shot}', "$env:WINDIR\Media\Alarm01.wav"); expect = @('audio PCM', 'audio via GVG PCM') }
    'wavadpcm' = @{ args = @('--quit-after', '2', '--shot', '1', '{shot}', "$pcmclips\adpcm.wav"); expect = @('pcm: WAV, not uncompressed audio we read', 'audio via Media Foundation') }
    'avi'      = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$aviclips\av.avi"); expect = @('video via GVG H.264 (D3D11)', 'audio via GVG AAC', 'H.264 in AVI', 'frames shown') }
    'avisw'    = @{ args = @('--no-hwdec', '--quit-after', '3', '--shot', '2', '{shot}', "$aviclips\av.avi"); expect = @('video via GVG H.264 (software)', 'audio via GVG AAC', 'frames shown') }
    'aviseek'  = @{ args = @('--start', '5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$aviclips\av.avi"); expect = @('video via GVG H.264', 'audio via GVG AAC', 'frames shown') }
    'avibf'    = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$aviclips\bf.avi"); expect = @('video via GVG H.264', 'frames shown') }
    'avibfseek' = @{ args = @('--no-hwdec', '--start', '5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$aviclips\bf.avi"); expect = @('video via GVG H.264', 'frames shown') }
    'aviodml'  = @{ args = @('--start', '5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$aviclips\odml.avi"); expect = @('video via GVG H.264', 'audio via GVG AAC', 'frames shown') }
    'avinoidx' = @{ args = @('--start', '5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$aviclips\noidx.avi"); expect = @('video via GVG H.264', 'audio via GVG AAC', 'frames shown') }
    'aviempty' = @{ args = @('--no-hwdec', '--quit-after', '7', '--shot', '6.2', '{shot}', "$aviclips\empty.avi"); expect = @('video via GVG H.264', 'frames shown') }
    'aviac3'   = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$aviclips\ac3.avi"); expect = @('video via GVG H.264', 'audio via GVG AC-3', 'frames shown') }
    'avipcm'   = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$aviclips\pcm.avi"); expect = @('video via GVG H.264', 'audio via GVG PCM', 'in AVI', 'frames shown') }
    'frag'     = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$fragclips\av.mp4"); expect = @('video via GVG H.264 (D3D11)', 'audio via GVG AAC', 'H.264 in MP4, 360 samples, 12.000 s', 'frames shown') }
    'fragseek' = @{ args = @('--no-hwdec', '--start', '7.5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$fragclips\av.mp4"); expect = @('video via GVG H.264 (software)', 'audio via GVG AAC', 'frames shown') }
    'fragbf'   = @{ args = @('--start', '3', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$fragclips\bf.mp4"); expect = @('video via GVG H.264', 'audio via GVG AAC', 'frames shown') }
    'fragfrom' = @{ args = @('--start', '9', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$fragclips\from.mp4"); expect = @('video via GVG H.264', 'audio via GVG AAC', 'H.264 in MP4, 360 samples, 12.000 s', 'frames shown') }
    'fragwin'  = @{ args = @('--no-hwdec', '--quit-after', '3', '--shot', '2', '{shot}', "$media\winfrag.mp4"); expect = @('video via GVG H.264 (software)', 'audio via GVG AAC', 'H.264 in MP4, 240 samples, 8.000 s', 'frames shown') }
    'fragwinseek' = @{ args = @('--start', '5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$media\winfrag.mp4"); expect = @('video via GVG H.264', 'audio via GVG AAC', 'frames shown') }
    'fragpcm'  = @{ args = @('--start', '4', '--quit-after', '2', '--shot', '1', '{shot}', "$fragclips\pcm.mp4"); expect = @('video none', 'audio via GVG PCM') }
    'avidts'   = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$aviclips\dts.avi"); expect = @('video via GVG H.264', 'audio via GVG DTS', 'in AVI', 'frames shown') }
    'dtsvob'   = @{ args = @('--quit-after', '2', '--shot', '1', '{shot}', "$dtsclips\dts51.vob"); expect = @('video none', 'audio via GVG DTS', 'audio DTS', 'dts: 48000 Hz, 6 channels') }
    'dtsvobseek' = @{ args = @('--start', '5', '--quit-after', '2', '--shot', '1', '{shot}', "$dtsclips\dts51.vob"); expect = @('audio via GVG DTS') }
    'dtsts'    = @{ args = @('--quit-after', '2', '--shot', '1', '{shot}', "$dtsclips\dts51.m2ts"); expect = @('video none', 'audio via GVG DTS', 'MPEG-TS') }
    'dtstsseek' = @{ args = @('--start', '5', '--quit-after', '2', '--shot', '1', '{shot}', "$dtsclips\dts51.m2ts"); expect = @('audio via GVG DTS') }
    'dtsmka'   = @{ args = @('--quit-after', '2', '--shot', '1', '{shot}', "$dtsclips\dts51.mka"); expect = @('audio via GVG DTS', 'Matroska') }
    'dtsmp4'   = @{ args = @('--quit-after', '2', '--shot', '1', '{shot}', "$dtsclips\dts51.mp4"); expect = @('audio via GVG DTS', 'in MP4') }
    'dtsmp4seek' = @{ args = @('--start', '5', '--quit-after', '2', '--shot', '1', '{shot}', "$dtsclips\dts51.mp4"); expect = @('audio via GVG DTS') }
    'dtsvideo' = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$dtsclips\dtsv.vob"); expect = @('video via GVG H.264', 'audio via GVG DTS', 'frames shown') }
    'dtsvideoseek' = @{ args = @('--no-hwdec', '--start', '5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$dtsclips\dtsv.vob"); expect = @('video via GVG H.264', 'audio via GVG DTS', 'frames shown') }
    'dtsbd'    = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$dtsclips\dtsv.m2ts"); expect = @('video via GVG H.264', 'audio via GVG DTS', 'frames shown') }
    'dtsbdseek' = @{ args = @('--no-hwdec', '--start', '5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$dtsclips\dtsv.m2ts"); expect = @('video via GVG H.264', 'audio via GVG DTS', 'frames shown') }
    'wav24'    = @{ args = @('--quit-after', '2', '--shot', '1', '{shot}', "$pcmclips\i24.wav"); expect = @('video none', 'audio via GVG PCM', 'pcm: WAV, 48000 Hz, 2 channels, 24 bits') }
    'wav24seek' = @{ args = @('--start', '5', '--quit-after', '2', '--shot', '1', '{shot}', "$pcmclips\i24.wav"); expect = @('audio via GVG PCM') }
    'wav51'    = @{ args = @('--quit-after', '2', '--shot', '1', '{shot}', "$pcmclips\x51.wav"); expect = @('audio via GVG PCM', '6 channels') }
    'wavf32'   = @{ args = @('--quit-after', '2', '--shot', '1', '{shot}', "$pcmclips\f32.wav"); expect = @('audio PCM float', 'audio via GVG PCM') }
    'rf64'     = @{ args = @('--quit-after', '2', '--shot', '1', '{shot}', "$pcmclips\rf64.wav"); expect = @('audio via GVG PCM', 'pcm: RF64') }
    'aiff'     = @{ args = @('--quit-after', '2', '--shot', '1', '{shot}', "$pcmclips\i16.aiff"); expect = @('video none', 'audio via GVG PCM', 'pcm: AIFF', 'tags: AIFF: title yes, artist yes') }
    'au'       = @{ args = @('--quit-after', '2', '--shot', '1', '{shot}', "$pcmclips\i16.au"); expect = @('video none', 'audio via GVG PCM', 'pcm: AU') }
    'pcmmka'   = @{ args = @('--quit-after', '2', '--shot', '1', '{shot}', "$pcmclips\i16.mka"); expect = @('audio via GVG PCM', 'A_PCM/INT/LIT') }
    'pcmmkaseek' = @{ args = @('--start', '5', '--quit-after', '2', '--shot', '1', '{shot}', "$pcmclips\i16.mka"); expect = @('audio via GVG PCM') }
    'pcmmov'   = @{ args = @('--quit-after', '2', '--shot', '1', '{shot}', "$pcmclips\i16.mov"); expect = @('audio via GVG PCM', 'sowt') }
    'pcmmovseek' = @{ args = @('--start', '5', '--quit-after', '2', '--shot', '1', '{shot}', "$pcmclips\i16.mov"); expect = @('audio via GVG PCM') }
    'pcmasf'   = @{ args = @('--quit-after', '2', '--shot', '1', '{shot}', "$pcmclips\i16.asf"); expect = @('audio via GVG PCM', 'in ASF') }
    'dvdlpcm'  = @{ args = @('--quit-after', '2', '--shot', '1', '{shot}', "$pcmclips\dvd24.vob"); expect = @('video none', 'audio via GVG PCM', 'audio LPCM', 'DVD LPCM, 48000 Hz, 2 channels, 24 bits') }
    'dvdlpcmseek' = @{ args = @('--start', '5', '--quit-after', '2', '--shot', '1', '{shot}', "$pcmclips\dvd24.vob"); expect = @('audio via GVG PCM') }
    'dvdvideo' = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$pcmclips\dvdv.vob"); expect = @('video via GVG H.264', 'audio via GVG PCM', 'DVD LPCM', 'frames shown') }
    'dvdvideoseek' = @{ args = @('--no-hwdec', '--start', '5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$pcmclips\dvdv.vob"); expect = @('video via GVG H.264', 'audio via GVG PCM', 'frames shown') }
    'bdlpcm'   = @{ args = @('--quit-after', '2', '--shot', '1', '{shot}', "$pcmclips\bd51.m2ts"); expect = @('video none', 'audio via GVG PCM', 'Blu-ray LPCM, 48000 Hz, 6 channels, 24 bits') }
    'bdlpcmseek' = @{ args = @('--start', '5', '--quit-after', '2', '--shot', '1', '{shot}', "$pcmclips\bd51.m2ts"); expect = @('audio via GVG PCM') }
    'bdvideo'  = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$pcmclips\bdv.m2ts"); expect = @('video via GVG H.264', 'audio via GVG PCM', 'Blu-ray LPCM', 'frames shown') }
    'bdvideoseek' = @{ args = @('--no-hwdec', '--start', '5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$pcmclips\bdv.m2ts"); expect = @('video via GVG H.264', 'audio via GVG PCM', 'frames shown') }
    'outage'   = @{ args = @('--audio-outage', '1', '1.5', '--quit-after', '4', '--shot', '3.5', '{shot}', "$media\av.mp4"); expect = @('playing without sound', 'device works again', 'frames shown') }
    'nodevice' = @{ args = @('--audio-outage', '0', '30', '--quit-after', '6.5', '--shot', '6', '{shot}', "$media\audio.m4a"); expect = @('playing without sound', 'sleep allowed') }
    'missing'  = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$media\does-not-exist.mp4"); expect = @('file not found') }
    'notmedia' = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$root\build.bat"); expect = @('unsupported file type') }
}
if (Test-Path $hevc10) {
    # A GPU without an HEVC Main 10 decoder (this one's driver may list none) falls back to software on its own.
    $profiles = Join-Path $out 'gpu-profiles.txt'
    $p = Start-Process -FilePath $exe -ArgumentList '--compare --gpu-profiles' -RedirectStandardError $profiles -PassThru -Wait
    $gpu10 = (Test-Path $profiles) -and (Select-String -Path $profiles -Pattern 'HEVC Main 10' -SimpleMatch -Quiet)
    $via10 = if ($gpu10) { 'video via GVG HEVC (D3D11)' } else { 'video via GVG HEVC (software)' }
    $scenarios['hevc10'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', $hevc10); expect = @($via10, 'profile 2', 'frames shown') }
    $scenarios['hevc10sw'] = @{ args = @('--no-hwdec', '--quit-after', '3', '--shot', '2', '{shot}', $hevc10); expect = @('video via GVG HEVC (software)', 'profile 2', 'frames shown') }
    $scenarios['hevc10seek'] = @{ args = @('--no-hwdec', '--start', '5.5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', $hevc10); expect = @('video via GVG HEVC (software)', 'frames shown') }
}
if (Test-Path "$media\av.ts") {
    $scenarios['ts'] = @{ args = @('--quit-after', '4', '--shot', '2', '{shot}', "$media\av.ts"); expect = @('video via GVG H.264 (D3D11)', 'MPEG-TS', 'audio via GVG AAC', 'frames shown') }
    $scenarios['tsseek'] = @{ args = @('--no-hwdec', '--start', '7.5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$media\av.ts"); expect = @('video via GVG H.264 (software)', 'audio via GVG AAC', 'frames shown') }
}
if (Test-Path "$media\ac3.m2ts") {
    $scenarios['m2ts'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$media\ac3.m2ts"); expect = @('MPEG-TS', 'audio via GVG AC-3', 'frames shown') }
    $scenarios['m2tsseek'] = @{ args = @('--start', '5.5', '--quit-after', '2', '--shot', '1', '{shot}', "$media\ac3.m2ts"); expect = @('audio via GVG AC-3', 'frames shown') }
}
if (Test-Path "$media\hevc10.ts") {
    $scenarios['hevc10ts'] = @{ args = @('--no-hwdec', '--start', '5.5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$media\hevc10.ts"); expect = @('video via GVG HEVC (software)', 'MPEG-TS', 'frames shown') }
}
if (Test-Path "$media\av.mkv") {
    $scenarios['mkv'] = @{ args = @('--quit-after', '4', '--shot', '2', '{shot}', "$media\av.mkv"); expect = @('video via GVG H.264 (D3D11)', 'audio via GVG AAC', 'frames shown') }
    $scenarios['mkvseek'] = @{ args = @('--no-hwdec', '--start', '7.5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$media\live.mkv"); expect = @('video via GVG H.264 (software)', 'audio via GVG AAC', 'frames shown') }
}
if (Test-Path "$picsubs\pgs.m2ts") {
    $scenarios['picsubidx'] = @{ args = @('--quit-after', '5', '--shot', '4.6', '{shot}', '--sub', "$picsubs\vobsub.idx", "$media\av.mp4"); expect = @('subs: VobSub file, 4 pictures', 'subs: 1 on screen at 1.0', 'subs: 1 on screen at 4.0') }
    $scenarios['picsubsup'] = @{ args = @('--quit-after', '5', '--shot', '4.6', '{shot}', '--sub', "$picsubs\pgs.sup", "$media\av.mp4"); expect = @('subs: PGS file, 4 pictures', 'subs: 1 on screen at 1.0', 'subs: 0 on screen at 3.0') }
    # (the last picture leaves at 11.5: time to get there after the opening seek)
    $scenarios['picsubopen'] = @{ args = @('--start', '7.5', '--quit-after', '5.6', '--shot', '3', '{shot}', '--sub', "$picsubs\vobsub.idx", "$media\av.mp4"); expect = @('subs: 1 on screen at 8.0', 'subs: 0 on screen at 11.') }
    $scenarios['picsubmkv'] = @{ args = @('--sub-track', '1', '--quit-after', '3.5', '--shot', '2.5', '{shot}', "$picsubs\picsubs.mkv"); expect = @('subs: track 1, VobSub in Matroska, pictures, the stream''s palette', 'subs: 1 on screen at 1.0') }
    $scenarios['picsubmkvpgs'] = @{ args = @('--sub-track', '2', '--start', '3.5', '--quit-after', '2.5', '--shot', '2', '{shot}', "$picsubs\picsubs.mkv"); expect = @('subs: track 2, PGS in Matroska', 'subs: 1 on screen at 4.0') }
    $scenarios['picsubm2ts'] = @{ args = @('--sub-track', '1', '--start', '9.5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$picsubs\pgs.m2ts"); expect = @('subs: track 1, PGS in MPEG-TS', 'subs: 1 on screen at 9.5') }
}
if (Test-Path "$media\chap.mkv") {
    $scenarios['mkvchapter'] = @{ args = @('--next-chapter', '1.5', '--quit-after', '3.5', '--shot', '3', '{shot}', "$media\chap.mkv"); expect = @('chapters: 3', 'chapter: 2 of 3 at 4.003 s', 'frames shown') }
}
if (Test-Path "$dvddir\VIDEO_TS\VIDEO_TS.IFO") {
    $t1 = 'dvd: title 1 of 2 (title set 1): 2 cells, 2 chapters, 2 audio streams, 2 VOB files'
    $scenarios['dvdfolder'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', $dvddir); expect = @($t1, 'DVD-Video', 'video via GVG H.264', 'audio via GVG PCM (track 1)', 'duration 16.000 s', 'chapters: 2', 'frames shown') }
    $scenarios['dvdcell'] = @{ args = @('--no-hwdec', '--start', '6.5', '--quit-after', '4', '--shot', '3', '{shot}', $dvddir); expect = @($t1, 'video via GVG H.264 (software)', 'frames shown') }
    $scenarios['dvdcellseek'] = @{ args = @('--start', '11', '--quit-after', '2.5', '--shot', '1.5', '{shot}', $dvddir); expect = @($t1, 'frames shown') }
    $scenarios['dvdtitle'] = @{ args = @('--title', '2', '--quit-after', '3', '--shot', '2', '{shot}', "$dvddir\VIDEO_TS\VIDEO_TS.IFO"); expect = @('dvd: 2 titles; dvd (title 2)', 'dvd: title 2 of 2 (title set 2): 1 cells, 1 chapters, 1 audio streams, 1 VOB files', 'audio via GVG DTS', 'duration 8.000 s', 'frames shown') }
    $scenarios['dvdswitchtitle'] = @{ args = @('--title', '2', '--switch-title', '1', '1', '--cycle-audio', '2', '--quit-after', '3.5', '--shot', '3', '{shot}', "$dvddir\VIDEO_TS"); expect = @('dvd: 2 titles; dvd (title 2)', 'dvd: 2 titles; dvd (title 1)', 'chapters: 2', 'audio: now track 2, DTS, 48000 Hz, 6 channels', 'frames shown') }
    $scenarios['dvdbackup'] = @{ args = @('--quit-after', '2', '--shot', '1.5', '{shot}', "$dvddir\VIDEO_TS\VTS_02_0.IFO"); expect = @('dvd: 1 titles; dvd', 'dvd: title 1 of 1 (title set 2)', 'audio via GVG DTS', 'frames shown') }
    $scenarios['dvdaudio'] = @{ args = @('--audio-track', '2', '--quit-after', '3', '--shot', '2', '{shot}', "$dvddir\VIDEO_TS\VTS_01_0.IFO"); expect = @('dvd: title 1 of 1 (title set 1)', 'audio via GVG DTS (track 2)', 'frames shown') }
    $scenarios['dvdaudioswitch'] = @{ args = @('--cycle-audio', '1.5', '--quit-after', '3', '--shot', '2', '{shot}', $dvddir); expect = @('audio via GVG PCM (track 1)', 'audio: now track 2, DTS, 48000 Hz, 6 channels', 'frames shown') }
    $scenarios['dvdchapter'] = @{ args = @('--next-chapter', '1.5', '--quit-after', '3.5', '--shot', '3', '{shot}', $dvddir); expect = @('chapter: 2 of 2 at 8.000 s', 'frames shown') }
    $scenarios['dvdsub'] = @{ args = @('--sub-track', '1', '--quit-after', '3.5', '--shot', '2.2', '{shot}', $dvddir); expect = @('subs: 2 tracks in the file', 'subs: track 1, VobSub in DVD-Video, pictures, the stream''s palette', 'subs: 1 on screen at 1.0') }
    $scenarios['dvdsubcell'] = @{ args = @('--sub-track', '2', '--start', '12.5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', $dvddir); expect = @('subs: track 2, VobSub in DVD-Video', 'subs: 1 on screen at 12.5') }
    # (the clock may read 0.999 when the picture at 1.0 goes up)
    $scenarios['vobsubs'] = @{ args = @('--sub-track', '1', '--quit-after', '2.5', '--shot', '2.2', '{shot}', "$dvddir\VIDEO_TS\VTS_01_1.VOB"); expect = @('subs: track 1, VobSub in MPEG-PS, pictures, no palette: plain colours', 'subs: 1 on screen at [01].[09]') }
    $scenarios['dvdlastchapter'] = @{ args = @('--start', '9', '--next-chapter', '1', '--quit-after', '2', '--shot', '1.5', '{shot}', $dvddir); expect = @('chapter: none after 2', 'frames shown') }
}
if (Test-Path "$media\heaacv2.m4a") {
    $scenarios['heaac'] = @{ args = @('--quit-after', '3', '--shot', '1', '{shot}', "$media\heaac.m4a"); expect = @('video none', 'audio via GVG HE-AAC', 'aac: HE-AAC, 44100 Hz, 2 channels') }
    $scenarios['heaacseek'] = @{ args = @('--start', '6.5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$media\heaac.m4a"); expect = @('audio via GVG HE-AAC') }
    $scenarios['heaacv2'] = @{ args = @('--quit-after', '3', '--shot', '1', '{shot}', "$media\heaacv2.m4a"); expect = @('video none', 'audio via GVG HE-AAC v2', 'aac: HE-AAC v2, 44100 Hz, 2 channels') }
}
if (Test-Path "$media\heaacds.m4a") {
    $scenarios['heaacds'] = @{ args = @('--quit-after', '3', '--shot', '1', '{shot}', "$media\heaacds.m4a"); expect = @('video none', 'audio via GVG HE-AAC', 'aac: HE-AAC (downsampled SBR), 22050 Hz, 2 channels') }
}
if (Test-Path "$mp4vclips\expected.json") {
    $m4 = 'video via GVG MPEG-4 Part 2 (software)'
    $scenarios['mpeg4avi'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$mp4vclips\asp.avi"); expect = @($m4, 'mpeg4: AVI, MPEG-4 Part 2 (Advanced Simple profile) 320x176', 'audio none', 'frames shown') }
    $scenarios['mpeg4packed'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$mp4vclips\packed.avi"); expect = @($m4, 'packed B frames', 'frames shown') }
    $scenarios['mpeg4mp4'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$mp4vclips\asp.mp4"); expect = @($m4, 'mpeg4: MP4', 'frames shown') }
    $scenarios['mpeg4seek'] = @{ args = @('--start', '1.6', '--quit-after', '1.5', '--shot', '1', '{shot}', "$mp4vclips\asp.mkv"); expect = @($m4, 'mpeg4: Matroska', 'frames shown') }
    $scenarios['mpeg4vfw'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$mp4vclips\vfw.mkv"); expect = @($m4, 'mpeg4: Matroska', 'packed B frames', 'frames shown') }
    $scenarios['mpeg4ts'] = @{ args = @('--start', '1.6', '--quit-after', '1.5', '--shot', '1', '{shot}', "$mp4vclips\asp.ts"); expect = @($m4, 'mpeg4: MPEG-TS', 'frames shown') }
    $scenarios['mpeg4qpel'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$mp4vclips\qpel.mkv"); expect = @($m4, 'quarter-sample, MPEG quantisation', 'frames shown') }
    $scenarios['mpeg4dp'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$mp4vclips\dp.avi"); expect = @($m4, '(Simple profile)', 'data partitioning (reversible)', 'frames shown') }
    $scenarios['mpeg4il'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$mp4vclips\interlaced.mkv"); expect = @($m4, ', interlaced', 'frames shown') }
    $scenarios['mpeg4gmc'] = @{ args = @('--start', '0.5', '--quit-after', '1.2', '--shot', '0.8', '{shot}', "$mp4vclips\gmc.avi"); expect = @($m4, 'global motion compensation', 'frames shown') }
}
if (Test-Path "$tagged\music_tagged.flac") {
    $all = 'title yes, artist yes, album yes'
    $tagfiles = [ordered]@{
        'tagflac' = @('music_tagged.flac', "tags: FLAC: $all, picture embedded")
        'tagm4a'  = @('music_tagged.m4a', "tags: MP4: $all, picture embedded")
        'tagmka'  = @('music_tagged.mka', "tags: Matroska: $all, picture embedded")
        'tagmp3'  = @('music_v23.mp3', "tags: ID3v2.3: $all, picture embedded")
        'tagmp3v4' = @('music_v24.mp3', "tags: ID3v2.4: $all, picture embedded")
        'tagopus' = @('music.opus', "tags: Ogg: $all, picture embedded")
        'tagwav'  = @('music.wav', "tags: RIFF: $all, picture none")
        'tagfolder' = @('folder\music.m4a', 'picture from the folder')
    }
    foreach ($k in $tagfiles.Keys) {
        $scenarios[$k] = @{ args = @('--quit-after', '2.5', '--shot', '2', '{shot}', "$tagged\$($tagfiles[$k][0])"); expect = @($tagfiles[$k][1]) }
    }
}
# Pictures (PNG through our decoder, JPEG through Windows') and going through a folder with --next-file, as the
# arrows at the window's edges do: from a picture to the next, and from one test clip to the next (av.mp4, av.ts).
$picdir = Join-Path $media 'pictures'
if (-not (Test-Path "$picdir\b.png")) {
    Write-Host "drawing test pictures ..."
    Add-Type -AssemblyName System.Drawing
    New-Item -ItemType Directory -Force $picdir | Out-Null
    foreach ($p in @(@('a.jpg', [System.Drawing.Imaging.ImageFormat]::Jpeg), @('b.png', [System.Drawing.Imaging.ImageFormat]::Png))) {
        $bmp = New-Object System.Drawing.Bitmap 960, 540
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        $g.Clear([System.Drawing.Color]::FromArgb(40, 70, 140))
        $g.FillEllipse([System.Drawing.Brushes]::Orange, 300, 100, 360, 360)
        $g.DrawString($p[0], (New-Object System.Drawing.Font 'Segoe UI', 48), [System.Drawing.Brushes]::White, 40, 40)
        $bmp.Save((Join-Path $picdir $p[0]), $p[1])
        $g.Dispose(); $bmp.Dispose()
    }
}
$scenarios['picpng'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$picdir\b.png"); expect = @('image: PNG 960x540 via GVG PNG') }
if ($python -and -not (Test-Path "$picdir\c.gif")) { # three frames, from tests\gif_check.py's writer
    & $python.Source -c "import sys; sys.path.insert(0, r'$PSScriptRoot'); from gif_check import gif; p=[(20,30,60),(250,200,40),(255,255,255)]; f=[dict(x=0,y=0,w=120,h=80,idx=[[1 if (x-20-30*i)**2+(y-40)**2<200 else 0 for x in range(120)] for y in range(80)],delay=20) for i in range(3)]; open(r'$picdir\c.gif','wb').write(gif(120,80,f,p))"
}
# WebP, HEIC, AVIF, APNG and HEIF image sequences from the suites tests\webp_enc.py, tests\heif_mux.py,
# tests\apng_enc.py and tests\heifseq_mux.py write, when they're there
# HDR video (PQ, BT.2020): Netflix's HDR AVIF test picture's AV1 as a second of video (tests\avif_to_ivf.py)
$hdrsrc = Join-Path $root 'build\realtest\av1-avif\testFiles\Netflix\avif\hdr_cosmos01000_cicp9-16-9_yuv420_limited_qp20.avif'
if ($python -and -not (Test-Path "$media\hdr_pq.ivf") -and (Test-Path $hdrsrc)) { & py -3.11 (Join-Path $root 'tests\avif_to_ivf.py') $hdrsrc "$media\hdr_pq.ivf" 30 | Out-Null }
if (Test-Path "$media\hdr_pq.ivf") {
    $scenarios['hdrvideo'] = @{ args = @('--quit-after', '2', '--shot', '1', '{shot}', "$media\hdr_pq.ivf"); expect = @("video colour: PQ (HDR), BT.2020's primaries", 'av1: 30 frames shown') }
    $scenarios['hdrvideowide'] = @{ args = @('--display-wide', '2.5,4', '--quit-after', '2', '--shot', '1', '{shot}', "$media\hdr_pq.ivf"); expect = @("video colour: PQ (HDR)", 'swap chain scRGB', 'av1: 30 frames shown') }
}
$picsuite = @{ 'd.webp' = 'build\webpcheck\an_blend_partial.webp'; 'e.heic' = 'build\heifcheck\h_grid_2x2.heic'; 'f.avif' = 'build\heifcheck\a_alpha.avif'
               'g.png' = 'build\apngcheck\many_60_rgba8.png'; 'h.avif' = 'build\heifseq\as_alpha.avif'; 'i.heic' = 'build\heifseq\hs_alpha.heic'
               'j.bmp' = 'build\bmpcheck\rle8_64x40.bmp'; 'k.tif' = 'build\tiffcheck\win_ccitt3_blackwhite_1728x100.tif'
               'l.png' = 'build\icccheck\pictures\png_cicp_2020_pq.png'; 'm.tif' = 'build\tiffcheck\pages4_fax.tif'
               'n.jpg' = 'build\gainmapcheck\01_basic_quarter.jpg' }
foreach ($k in $picsuite.Keys) {
    $from = Join-Path $root $picsuite[$k]
    if (-not (Test-Path "$picdir\$k") -and (Test-Path $from)) { Copy-Item $from "$picdir\$k" }
}
if (Test-Path "$picdir\d.webp") { $scenarios['picwebp'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$picdir\d.webp"); expect = @('via GVG WebP', 'an animation of') } }
if (Test-Path "$picdir\e.heic") { $scenarios['picheic'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$picdir\e.heic"); expect = @('image: HEIF, HEVC, 4 tiles', 'via GVG HEIF') } }
if (Test-Path "$picdir\f.avif") { $scenarios['picavif'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$picdir\f.avif"); expect = @('image: HEIF, AV1, 1 tile, alpha', 'via GVG HEIF') } }
if (Test-Path "$picdir\g.png") { $scenarios['picapng'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$picdir\g.png"); expect = @('APNG (60 frames)', 'via GVG PNG', 'an animation of 60 frames') } }
if (Test-Path "$picdir\h.avif") { $scenarios['picavifseq'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$picdir\h.avif"); expect = @('image: HEIF image sequence, AV1, 5 frames, alpha', 'via GVG HEIF', 'an animation of 5 frames') } }
if (Test-Path "$picdir\j.bmp") { $scenarios['picbmp'] = @{ args = @('--display-profile', 'srgb', '--quit-after', '1.5', '--shot', '1', '{shot}', "$picdir\j.bmp"); expect = @('BMP (8-bit, RLE)', 'via GVG BMP') } }
if (Test-Path "$picdir\k.tif") { $scenarios['pictiff'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$picdir\k.tif"); expect = @('TIFF (Group 3)', 'via GVG TIFF') } }
if (Test-Path "$picdir\l.png") { $scenarios['picpq'] = @{ args = @('--display-profile', 'srgb', '--quit-after', '1.5', '--shot', '1', '{shot}', "$picdir\l.png"); expect = @('colour managed: primaries 9, transfer 16', 'via GVG PNG') } }
# the name in the bottom bar clicked: the path box over the picture, and over a video playing on
$scenarios['picpathbox'] = @{ args = @('--path-box', '0.5', '--quit-after', '1.5', '--shot', '1', '{shot}', "$picdir\a.jpg"); expect = @('path box: shown', 'via GVG JPEG') }
$scenarios['vidpathbox'] = @{ args = @('--path-box', '0.5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$media\bf.mp4"); expect = @('path box: shown', 'frames shown') }
# narrow windows: the name on a line of its own above the bar (video: and the time shortened), a long one cut to fit
$longdir = Join-Path $media 'longname'
$longpic = Join-Path $longdir 'A holiday picture with a rather long file name taken on the beach.jpg'
if (-not (Test-Path $longpic) -and (Test-Path "$picdir\a.jpg")) { New-Item -ItemType Directory -Force $longdir | Out-Null; Copy-Item "$picdir\a.jpg" $longpic }
$scenarios['vidnarrow'] = @{ args = @('--window-size', '340,240', '--quit-after', '2', '--shot', '1', '{shot}', "$media\bf.mp4"); expect = @('frames shown') }
if (Test-Path $longpic) { $scenarios['picnarrow'] = @{ args = @('--window-size', '400,300', '--path-box', '0.8', '--quit-after', '1.5', '--shot', '0.5', '{shot}', $longpic); expect = @('via GVG JPEG', 'path box: shown') } }
# a TIFF's pages: started at page 2, Page Down to page 3
if (Test-Path "$picdir\m.tif") { $scenarios['pictiffpages'] = @{ args = @('--page', '2', '--next-page', '0.6', '--quit-after', '1.8', '--shot', '1.3', '{shot}', "$picdir\m.tif"); expect = @('image: TIFF page 2 of 4 (IFD 1)', 'nav: page 3 of 4', 'image: TIFF page 3 of 4 (IFD 2)', 'via GVG TIFF') } }
# an Ultra HDR JPEG as on an HDR display: its gain map applied (and as on an SDR one: not)
if (Test-Path "$picdir\n.jpg") { $scenarios['picgainmap'] = @{ args = @('--display-wide', '2.5,4', '--quit-after', '1.5', '--shot', '1', '{shot}', "$picdir\n.jpg"); expect = @('an HDR gain map (Ultra HDR): 1 channel', 'its HDR gain map applied at weight', 'swap chain scRGB', 'JPEG (HDR)') } }
if (Test-Path "$picdir\n.jpg") { $scenarios['picgainsdr'] = @{ args = @('--display-profile', 'srgb', '--quit-after', '1.5', '--shot', '1', '{shot}', "$picdir\n.jpg"); expect = @('an HDR gain map (Ultra HDR): 1 channel', 'JPEG (HDR)') } }
# as on an HDR display (SDR white 200 cd/m2, peak 800): an scRGB swap chain, the picture in wide colour
if (Test-Path "$picdir\l.png") { $scenarios['picwide'] = @{ args = @('--display-wide', '2.5,4', '--quit-after', '1.5', '--shot', '1', '{shot}', "$picdir\l.png"); expect = @('swap chain scRGB', 'to the display in wide colour (scRGB; headroom 4.00)', 'via GVG PNG') } }
if (Test-Path "$picdir\i.heic") { $scenarios['picheicseq'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$picdir\i.heic"); expect = @('image: HEIF image sequence, HEVC, 48 frames, alpha', 'via GVG HEIF', 'an animation of 48 frames') } }
$lastpic = (Get-ChildItem $picdir -File | Sort-Object Name | Select-Object -Last 1).FullName
$scenarios['picjpeg'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$picdir\a.jpg"); expect = @('image: JPEG 960x540 via GVG JPEG') }
$scenarios['picnext'] = @{ args = @('--next-file', '0.8', '--quit-after', '1.8', '--shot', '1.3', '{shot}', "$picdir\a.jpg"); expect = @('nav: next file', 'b.png', 'image: PNG') }
$scenarios['piclast'] = @{ args = @('--next-file', '0.8', '--quit-after', '1.5', '--shot', '1.1', '{shot}', $lastpic); expect = @('nav: no file after this one') }
if (Test-Path "$flvdir\av.flv") {
    $scenarios['flv'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$flvdir\av.flv"); expect = @('flv: video H.264', 'video via GVG H.264', 'audio via GVG AAC', 'frames shown') }
    $scenarios['flvseek'] = @{ args = @('--start', '6', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$flvdir\av_nometa.flv"); expect = @('video via GVG H.264', 'audio via GVG AAC', 'frames shown') }
}
if (Test-Path "$flvdir\hevc10.flv") {
    $scenarios['flvhevc'] = @{ args = @('--quit-after', '2.5', '--shot', '1.5', '{shot}', "$flvdir\hevc10.flv"); expect = @('flv: video HEVC', 'video via GVG HEVC', 'audio via GVG AAC', 'frames shown') }
}
if (Test-Path "$theoradir\yuv420.ogv") {
    $scenarios['theora'] = @{ args = @('--quit-after', '1.5', '--shot', '0.5', '{shot}', "$theoradir\yuv420.ogv"); expect = @('video via GVG Theora', 'frames shown') }
    $scenarios['theoraoffset'] = @{ args = @('--quit-after', '1.5', '--shot', '0.5', '{shot}', "$theoradir\odd.ogv"); expect = @('video via GVG Theora', 'frames shown') }
}
if (Test-Path "$mp43dir\div3.avi") {
    $scenarios['divx3'] = @{ args = @('--quit-after', '1.0', '--shot', '0.2', '{shot}', "$mp43dir\div3.avi"); expect = @('video via GVG MPEG-4 v3', 'frames shown') }
}
if (Test-Path "$mp42dir\mpg4.mkv") {
    $scenarios['mp42'] = @{ args = @('--quit-after', '1.0', '--shot', '0.2', '{shot}', "$mp42dir\div2.avi"); expect = @('video via GVG MPEG-4 v2', 'frames shown') }
    $scenarios['mpg4'] = @{ args = @('--quit-after', '1.0', '--shot', '0.2', '{shot}', "$mp42dir\mpg4.mkv"); expect = @('video via GVG MPEG-4 v1', 'frames shown') }
}
if (Test-Path "$oggchaindir\chain_theora.ogv") {
    $scenarios['oggchain'] = @{ args = @('--quit-after', '4', '--shot', '3', '{shot}', "$oggchaindir\chain_opus.opus"); expect = @('ogg: a chained file, 3 links', 'Opus: link 2 of 3', 'Opus: link 3 of 3') }
    $scenarios['oggchainmixed'] = @{ args = @('--quit-after', '2', '--shot', '1.5', '{shot}', "$oggchaindir\chain_mixed.ogg"); expect = @('audio via GVG Vorbis', 'Vorbis: link 2 of 2') }
    $scenarios['theorachain'] = @{ args = @('--quit-after', '1.5', '--shot', '1.0', '{shot}', "$oggchaindir\chain_theora.ogv"); expect = @('video via GVG Theora', 'theora: link 2 of 2', 'frames shown') }
}
if (Test-Path "$h263dir\sorenson.flv") {
    $scenarios['h263'] = @{ args = @('--quit-after', '1.5', '--shot', '0.3', '{shot}', "$h263dir\qcif.3gp"); expect = @('video via GVG H.263', 'frames shown') }
    $scenarios['h263pb'] = @{ args = @('--quit-after', '1.5', '--shot', '0.3', '{shot}', "$h263dir\pb.mkv"); expect = @('video via GVG H.263', 'frames shown') }
    $scenarios['sorenson'] = @{ args = @('--quit-after', '1.5', '--shot', '0.3', '{shot}', "$h263dir\sorenson.flv"); expect = @('flv: video Sorenson H.263', 'video via GVG Sorenson H.263', 'frames shown') }
}
if (Test-Path "$dvdir\mixed.avi") {
    $scenarios['dv'] = @{ args = @('--quit-after', '1.0', '--shot', '0.1', '{shot}', "$dvdir\pal.dv"); expect = @('dv: raw DV, DV 625/50 720x576 4:2:0 16:9', 'video via GVG DV', 'open: video shown at 1024x576', 'frames shown') }
    $scenarios['dvavi'] = @{ args = @('--quit-after', '1.0', '--shot', '0.1', '{shot}', "$dvdir\pal_type1.avi"); expect = @('dv: AVI, DV 625/50', 'video via GVG DV', 'frames shown') }
    $scenarios['dvcpro'] = @{ args = @('--quit-after', '1.0', '--shot', '0.1', '{shot}', "$dvdir\dvcpro.mov"); expect = @('DVCPRO 625/50 720x576 4:1:1 16:9', 'video via GVG DV', 'open: video shown at 1024x576', 'frames shown') }
}
# Real DV files (FFmpeg's public samples, downloaded into build\samples\dv; tools\dvprobe checks them frame by
# frame): DV's sound, DVCPRO50 and DVCPRO HD 1080i. Shots a while in: a file with sound starts once the audio has.
$dvsamples = Join-Path $root 'build\samples\dv'
if (Test-Path "$dvsamples\pond.dv") {
    $scenarios['dvsound'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$dvsamples\pond.dv"); expect = @('dv audio: 44100 Hz, 16-bit, 2 channels', 'audio via GVG DV', 'video via GVG DV', 'open: video shown at 640x480', 'frames shown') }
}
if (Test-Path "$dvsamples\DVCPRO50_PCM_24BE.mov") {
    $scenarios['dvcpro50'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$dvsamples\DVCPRO50_PCM_24BE.mov"); expect = @('DVCPRO50 625/50 720x576 4:2:2', 'video via GVG DV', "the container's pixel aspect: 59:54 (703x576 shown as 768x576)", 'open: video shown at 768x576', 'frames shown') }
}
if (Test-Path "$dvsamples\DVCPROHD_1080i50.mov") {
    $scenarios['dvcprohd'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$dvsamples\DVCPROHD_1080i50.mov"); expect = @('DVCPRO HD 1080/50i 1440x1080 4:2:2 16:9', "the container's crop: 1416x1062 at 12,9 of 1440x1080", "the container's pixel aspect: 4:3 (1416x1062 shown as 1888x1062)", 'video via GVG DV', 'open: video shown at 1888x1062', 'frames shown') }
    $scenarios['dvcprohdseek'] = @{ args = @('--start', '4', '--quit-after', '2', '--shot', '1', '{shot}', "$dvsamples\DVCPROHD_1080i50.mov"); expect = @("the container's crop: 1416x1062 at 12,9 of 1440x1080", 'video via GVG DV', 'frames shown') }
}
# DVCPRO HD's eight sound channels, a pair to a DIF channel (tools\dvprobe\pro_audio.py fills real frames with tones)
$proaudio = Join-Path $root 'build\proaudio'
if (Test-Path "$proaudio\dvcprohd_1080i50.dif") {
    $scenarios['dvcprohdsound'] = @{ args = @('--audio-track', '3', '--quit-after', '1.5', '--shot', '1', '{shot}', "$proaudio\dvcprohd_1080i50.dif"); expect = @('dv audio: 48000 Hz, 16-bit, 2 channels (CH5, CH6 of 8)', 'audio via GVG DV (track 3)', 'video via GVG DV', 'frames shown') }
}
# MXF files (public samples in build\samples\mxf; tools\mxfprobe\mxf_check.py checks every picture and sample)
$mxfsamples = Join-Path $root 'build\samples\mxf'
if (Test-Path "$mxfsamples\PAL_SD_DV50_colorbar.mxf") {
    $scenarios['mxfdv50'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$mxfsamples\PAL_SD_DV50_colorbar.mxf"); expect = @('dv: MXF, DVCPRO50 625/50 720x576', 'video via GVG DV', 'audio via GVG PCM', 'frames shown') }
}
if (Test-Path "$mxfsamples\AVC-LongG_25_1080-59.94i.MXF") {
    $scenarios['mxfxavc'] = @{ args = @('--audio-track', '3', '--quit-after', '3', '--shot', '2', '{shot}', "$mxfsamples\AVC-LongG_25_1080-59.94i.MXF"); expect = @('H.264 in MXF, 168 samples', 'video via GVG H.264', 'audio via GVG PCM (track 3)', 'frames shown') }
}
if (Test-Path "$mxfsamples\C0023S01.mxf") {
    $scenarios['mxfproxy'] = @{ args = @('--quit-after', '2.5', '--shot', '1.5', '{shot}', "$mxfsamples\C0023S01.mxf"); expect = @('mpeg4: MXF, MPEG-4 Part 2', 'track: A-law in MXF, 8000 Hz', 'audio via GVG PCM', 'frames shown') }
}
if (Test-Path "$mxfsamples\h264_vid.mxf") {
    $scenarios['mxfseek'] = @{ args = @('--start', '4', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$mxfsamples\h264_vid.mxf"); expect = @('H.264 in MXF, 240 samples', 'video via GVG H.264', 'frames shown') }
}
if (Test-Path "$mxfsamples\camsvidonly.mxf") {
    $scenarios['mxfdvcprohd'] = @{ args = @('--audio-track', '2', '--quit-after', '1.5', '--shot', '0.2', '{shot}', "$mxfsamples\camsvidonly.mxf"); expect = @('dv: MXF, DVCPRO HD 720/50p 960x720', 'dv audio: 48000 Hz, 16-bit, 2 channels (CH3, CH4 of 8)', 'audio via GVG DV (track 2)', 'frames shown') }
}
if (Test-Path "$mxfsamples\pal_imx_720_576.mxf") {
    $scenarios['mxfd10'] = @{ args = @('--quit-after', '2', '--shot', '1', '{shot}', "$mxfsamples\pal_imx_720_576.mxf"); expect = @('mpeg2: MXF', 'video via GVG MPEG-2 (software)', 'frames shown') }
}
# D-10 (MPEG-2 4:2:2 I frames with eight-channel AES3 sound) in MXF, IMX in QuickTime; VC-3 (DNxHD, DNxHR) in MXF,
# QuickTime and a raw file (public samples; tests\vc3_samples.py checks the VC-3 ones against the reference decoder)
$d10samples = Join-Path $root 'build\samples\d10'
if (Test-Path "$d10samples\ebu_small_d10_50_audio_resampling_problem.mxf") {
    $scenarios['d10sound'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$d10samples\ebu_small_d10_50_audio_resampling_problem.mxf"); expect = @('mpeg2: MXF', 'D-10 AES3', 'video via GVG MPEG-2 (software)', 'audio via GVG PCM', 'frames shown') }
}
if (Test-Path "$d10samples\IMX50.mov") {
    $scenarios['imxmov'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$d10samples\IMX50.mov"); expect = @('video via GVG MPEG-2 (software)', 'frames shown') }
}
$vc3samples = Join-Path $root 'build\samples\vc3'
if (Test-Path "$vc3samples\DNxHD_from_Adobe_Premiere_Pro_CC.mxf") {
    $scenarios['vc3mxf'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$vc3samples\DNxHD_from_Adobe_Premiere_Pro_CC.mxf"); expect = @('vc3: MXF, VC-3 compression ID 1242', 'video via GVG VC-3 (software)', 'frames shown') }
    $scenarios['vc3seek'] = @{ args = @('--start', '3', '--quit-after', '2', '--shot', '1', '{shot}', "$vc3samples\DNxHD_from_Adobe_Premiere_Pro_CC.mxf"); expect = @('video via GVG VC-3 (software)', 'frames shown') }
}
if (Test-Path "$vc3samples\DNxHD100_cid1260_example.mov") {
    $scenarios['vc3thin'] = @{ args = @('--quit-after', '1.5', '--shot', '0.3', '{shot}', "$vc3samples\DNxHD100_cid1260_example.mov"); expect = @('VC-3 compression ID 1260', '1440x1080 4:2:2 8-bit interlaced', 'video via GVG VC-3 (software)', 'frames shown') }
}
if (Test-Path "$vc3samples\DNxHR_12bit444.mov") {
    $scenarios['vc3rgb'] = @{ args = @('--quit-after', '1.5', '--shot', '0.05', '{shot}', "$vc3samples\DNxHR_12bit444.mov"); expect = @('VC-3 compression ID 1270', '4096x2160 4:4:4 RGB 12-bit', 'video via GVG VC-3 (software)', 'frames shown') }
}
if (Test-Path "$vc3samples\ticket_4227_dnxhd_segfault_cut.dnxhd") {
    $scenarios['vc3raw'] = @{ args = @('--quit-after', '1.5', '--shot', '0.02', '{shot}', "$vc3samples\ticket_4227_dnxhd_segfault_cut.dnxhd"); expect = @('vc3: raw VC-3', 'video via GVG VC-3 (software)', 'frames shown') }
}
# Apple ProRes in QuickTime, MXF and Matroska (public samples; tests\prores_check.py checks them against FFmpeg)
$proressamples = Join-Path $root 'build\samples\prores'
if (Test-Path "$proressamples\AppleProRes422.mov") {
    $scenarios['proresmov'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$proressamples\AppleProRes422.mov"); expect = @('prores: MP4', '720x486 4:2:2 interlaced (bottom field first)', 'video via GVG ProRes (software)', 'frames shown') }
    $scenarios['proresseek'] = @{ args = @('--start', '6', '--quit-after', '2', '--shot', '1', '{shot}', "$proressamples\AppleProRes422.mov"); expect = @('video via GVG ProRes (software)', 'frames shown') }
}
if (Test-Path "$proressamples\prores.mxf") {
    $scenarios['proresmxf'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$proressamples\prores.mxf"); expect = @('prores: MXF', '1920x1080 4:2:2', 'video via GVG ProRes (software)', 'frames shown') }
}
if (Test-Path "$proressamples\ProRes_FCP.mov") {
    $scenarios['prores4444'] = @{ args = @('--quit-after', '1.5', '--shot', '0.5', '{shot}', "$proressamples\ProRes_FCP.mov"); expect = @('1920x1080 4:4:4 with 16-bit alpha', 'video via GVG ProRes (software)', 'frames shown') }
}
if (Test-Path "$proressamples\ProRes_FromHaali.mkv") {
    $scenarios['proresmkv'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', "$proressamples\ProRes_FromHaali.mkv"); expect = @('prores: Matroska', "Matroska's display size: 853 x 480", 'video via GVG ProRes (software)', 'open: video shown at 853x480', 'frames shown') }
}
# QuickTime's clean aperture ('clap'), shown as the player crops it (tests\clean_aperture.py checks the crops)
if (Test-Path "$proressamples\prores4444_with_transparency.mov") {
    $scenarios['cleanaperture'] = @{ args = @('--quit-after', '1.5', '--shot', '0.5', '{shot}', "$proressamples\prores4444_with_transparency.mov"); expect = @("MP4's clean aperture: 1888/1 x 1062/1", "the container's crop: 1888x1062 at 16,9 of 1920x1080", 'video via GVG ProRes (software)', 'open: video shown at 1888x1062', 'frames shown') }
}
if (Test-Path "$mjpegdir\mjpeg_fields.avi") {
    $scenarios['mjpeg'] = @{ args = @('--quit-after', '1.5', '--shot', '0.5', '{shot}', "$mjpegdir\mjpeg420_nodht.avi"); expect = @('video via GVG Motion JPEG', 'frames shown') }
    $scenarios['mjpegfields'] = @{ args = @('--quit-after', '1.5', '--shot', '0.5', '{shot}', "$mjpegdir\mjpeg_fields.avi"); expect = @('video via GVG Motion JPEG', 'frames shown') }
}
$scenarios['picgif'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$picdir\c.gif"); expect = @('image: GIF (3 frames)', 'via GVG GIF', 'an animation of 3 frames') }
# 3D models and drawings, one of each kind (tests\model_make.py; what's in them is checked by tests\model_check.py):
# shown, turned and zoomed, with their edges only, the folder's next one, and one cut short with a picture after it
$models = Join-Path $media 'models'
$fbxsamples = Join-Path $root 'build\samples\fbx\three'
if ($python -and -not (Test-Path "$models\c toys.fbx")) { & py -3.11 (Join-Path $PSScriptRoot 'model_make.py') $models }
if (Test-Path "$models\c toys.fbx") {
    $show = @('--quit-after', '2', '--shot', '1.2', '{shot}')
    $scenarios['modelstl'] = @{ args = $show + "$models\a ring.stl"; expect = @('model: STL (binary)', 'model: shown: STL', '2,304 triangles') }
    $scenarios['modelobj'] = @{ args = $show + "$models\b cube.obj"; expect = @('model: shown: OBJ', '1 textures') }
    $scenarios['model3mf'] = @{ args = $show + "$models\c boxes.3mf"; expect = @('model: shown: 3MF', 'mm') }
    $scenarios['modelfbx'] = @{ args = $show + "$models\c toys.fbx"; expect = @('model: shown: FBX 7.4 (binary)', '2,328 triangles', 'cm', '1 textures') }
    if (Test-Path "$fbxsamples\monkey_embedded_texture.fbx") { # (from three.js's examples; tests\fbx_real.py checks it and others)
        $scenarios['modelfbxreal'] = @{ args = $show + "$fbxsamples\monkey_embedded_texture.fbx"; expect = @('model: shown: FBX 7.4 (binary)', '970 triangles', '1 textures') }
    }
    $scenarios['modeldxf'] = @{ args = $show + "$models\d plate.dxf"; expect = @('model: shown: DXF', '(face-on)') }
    $scenarios['modelstep'] = @{ args = $show + "$models\e plate.step"; expect = @('model: shown: STEP (AP214)') }
    $scenarios['modelturn'] = @{ args = @('--view', 'front', '--look', 'mesh', '--orbit', '0.6', '200,120', '--zoom', '0.8', '2,600,400') + $show + "$models\e plate.step"; expect = @('model: shown: STEP (AP214)') }
    $scenarios['modelcut'] = @{ args = @('--cut', 'x,40') + $show + "$models\e plate.step"; expect = @('5068 of its triangles make solids, 0 more uneven ones, 0 are open surfaces', 'model: shown: STEP (AP214)') } # (tests\measure_check.py checks the cuts and the measuring, tests\faces_check.py measuring whole faces)
    $scenarios['modelnext'] = @{ args = @('--next-file', '0.8', '--quit-after', '2.5', '--shot', '2', '{shot}', "$models\a ring.stl"); expect = @('nav: next file', 'b cube.obj', 'model: shown: OBJ') }
    $scenarios['modelbad'] = @{ args = $show + "$models\f cut short.stp"; expect = @('open failed: ', 'no solids or surfaces') }
    $scenarios['modelbadnext'] = @{ args = @('--next-file', '0.8', '--quit-after', '2.5', '--shot', '2', '{shot}', "$models\f cut short.stp"); expect = @('open failed: ', 'nav: next file', 'g picture.png', 'via GVG PNG') }
}
# SVGs (tests\svg_check.py writes them, and checks that the window answers meanwhile): one drawn at once, one with text, one
# with a mask, a pattern and an arrowhead (tests\svgeffect_check.py checks those in detail), one with filters
# (tests\svgfilter_check.py checks those), one with a font and a drawing packed in it (tests\svgpacked_check.py), one that
# would take hours, shown as being opened and given up after 15 seconds, and the next file while it's drawn; a broken one
$svgdir = Join-Path $media 'svg'
if ($python -and -not (Test-Path "$svgdir\i half clear.svg")) { & py -3.11 (Join-Path $PSScriptRoot 'svg_check.py') --make $svgdir }
if (Test-Path "$svgdir\f effects.svg") {
    $scenarios['svg'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$svgdir\a styled.svg"); expect = @('image: SVG (100 x 100, drawn at 1024 x 1024)', 'via Direct2D') }
    $scenarios['svgtext'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$svgdir\e text.svg"); expect = @('image: SVG (100 x 100, drawn at 1024 x 1024)', 'via Direct2D') }
    $scenarios['svgeffects'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$svgdir\f effects.svg"); expect = @('image: SVG (100 x 100, drawn at 1024 x 1024)', 'via Direct2D') }
    $scenarios['svgfilters'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$svgdir\g filters.svg"); expect = @('image: SVG (100 x 100, drawn at 1024 x 1024)', 'via Direct2D') }
    if (Test-Path "$svgdir\h packed.svg") { $scenarios['svgpacked'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$svgdir\h packed.svg"); expect = @('image: SVG (100 x 100, drawn at 1024 x 1024)', 'via Direct2D') } }
    # (a see-through one: what's behind it is checked by tests\ground_check.py)
    $scenarios['clear'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$svgdir\c plain.svg"); expect = @('image: see-through: on a light ground', 'via Direct2D') }
    $scenarios['svgslow'] = @{ args = @('--quit-after', '17.5', '--shot', '2', '{shot}', "$svgdir\b copies.svg"); expect = @('loading goes on behind the window', 'open failed: it would take too long to draw') }
    $scenarios['svgslowshown'] = @{ args = @('--quit-after', '17.5', '--shot', '17', '{shot}', "$svgdir\b copies.svg"); expect = @('open failed: it would take too long to draw') }
    $scenarios['svgslownext'] = @{ args = @('--next-file', '1', '--quit-after', '2.5', '--shot', '2', '{shot}', "$svgdir\b copies.svg"); expect = @('loading goes on behind the window', 'nav: next file', 'image: not waited for: stopped', 'c plain.svg', 'via Direct2D') }
    $scenarios['svgslowquit'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$svgdir\b copies.svg"); expect = @('image: not waited for: stopped') }
    $scenarios['svgbroken'] = @{ args = @('--quit-after', '1.5', '--shot', '1', '{shot}', "$svgdir\d broken.svg"); expect = @('open failed: the drawing is broken') }
}
$scenarios['videonext'] =@{ args = @('--next-file', '1', '--quit-after', '2.5', '--shot', '2', '{shot}', (Join-Path $media 'av.mp4')); expect = @('nav: next file', 'av.ts', 'frames shown') }
if ($HevcFile) {
    $scenarios['hevc'] = @{ args = @('--quit-after', '4', '--shot', '3', '{shot}', $HevcFile); expect = @('video via GVG HEVC', 'frames shown') }
    $scenarios['hevcseek'] = @{ args = @('--start', '3', '--quit-after', '3', '--shot', '2', '{shot}', $HevcFile); expect = @('video via GVG HEVC', 'frames shown') }
    $scenarios['hevcsw'] = @{ args = @('--no-hwdec', '--quit-after', '4', '--shot', '3', '{shot}', $HevcFile); expect = @('video via GVG HEVC (software)', 'frames shown') }
    $scenarios['hevcswseek'] = @{ args = @('--no-hwdec', '--start', '3', '--quit-after', '3', '--shot', '2', '{shot}', $HevcFile); expect = @('video via GVG HEVC (software)', 'frames shown') }
}
if ($Mp3File) {
    $scenarios['mp3'] = @{ args = @('--quit-after', '3', '--shot', '1', '{shot}', $Mp3File); expect = @('audio via GVG MP3', 'video none') }
    $scenarios['mp3seek'] = @{ args = @('--start', '30', '--quit-after', '3', '--shot', '1', '{shot}', $Mp3File); expect = @('audio via GVG MP3', 'video none') }
}
if ($OpusFile) {
    $scenarios['opus'] = @{ args = @('--quit-after', '3', '--shot', '1', '{shot}', $OpusFile); expect = @('audio via GVG Opus', 'video none') }
    $scenarios['opusseek'] = @{ args = @('--start', '5', '--quit-after', '3', '--shot', '1', '{shot}', $OpusFile); expect = @('audio via GVG Opus', 'video none') }
}
if ($WebmFile) {
    $scenarios['webm'] = @{ args = @('--quit-after', '3', '--shot', '1', '{shot}', $WebmFile); expect = @('audio via GVG') }
    $scenarios['webmseek'] = @{ args = @('--start', '2', '--quit-after', '2.5', '--shot', '1', '{shot}', $WebmFile); expect = @('audio via GVG') }
}
if ($Vp8File) {
    $scenarios['vp8'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', $Vp8File); expect = @('video via GVG VP8', 'frames shown') }
    $scenarios['vp8seek'] = @{ args = @('--start', '2', '--quit-after', '2.5', '--shot', '1.5', '{shot}', $Vp8File); expect = @('video via GVG VP8', 'frames shown') }
}
if ($Vp9File) {
    $scenarios['vp9'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', $Vp9File); expect = @('video via GVG VP9 (D3D11)', 'frames shown') }
    $scenarios['vp9seek'] = @{ args = @('--start', '2', '--quit-after', '2.5', '--shot', '1.5', '{shot}', $Vp9File); expect = @('video via GVG VP9 (D3D11)', 'frames shown') }
}
if ($Ac3File) {
    $scenarios['ac3file'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', $Ac3File); expect = @('audio via GVG AC-3') }
    $scenarios['ac3fileseek'] = @{ args = @('--start', '10', '--quit-after', '2', '--shot', '1', '{shot}', $Ac3File); expect = @('audio via GVG AC-3') }
}
if ($Wma1File) {
    $scenarios['wma1'] = @{ args = @('--quit-after', '3', '--shot', '1', '{shot}', $Wma1File); expect = @('audio via GVG WMA', 'wma: WMA 1') }
    $scenarios['wma1seek'] = @{ args = @('--start', '20', '--quit-after', '2', '--shot', '1', '{shot}', $Wma1File); expect = @('audio via GVG WMA', 'wma: WMA 1') }
}
if ($Mpeg2File) {
    $scenarios['mpeg2'] = @{ args = @('--quit-after', '3', '--shot', '2', '{shot}', $Mpeg2File); expect = @('video via GVG MPEG-2', 'frames shown') }
    $scenarios['mpeg2seek'] = @{ args = @('--start', '2', '--quit-after', '2.5', '--shot', '1.5', '{shot}', $Mpeg2File); expect = @('video via GVG MPEG-2', 'frames shown') }
}
# HEVC range extensions in the player, from the JCT-VC conformance streams when they're unzipped in
# build\hevc\rext (see tests\hevc_conformance.py): 4:2:2 10-bit and 4:4:4 16-bit averaged down to 4:2:0
# for display. (None of those streams signals RGB in its VUI, so RGB's conversion isn't played here.)
$rext = Join-Path $root 'build\hevc\rext'
$r422 = Get-ChildItem "$rext\Main_422_10_A_RExt_Sony_2" -Recurse -Filter *.bin -ErrorAction SilentlyContinue | Select-Object -First 1
if ($r422) {
    $scenarios['hevc422'] = @{ args = @('--quit-after', '2', '--shot', '0.3', '{shot}', $r422.FullName); expect = @('video via GVG HEVC (software)', '4:2:2 10-bit', 'frames shown') }
}
$r444 = Get-ChildItem "$rext\GENERAL_16b_444_RExt_Sony_2" -Recurse -Filter *.bit -ErrorAction SilentlyContinue | Select-Object -First 1
if ($r444) {
    $scenarios['hevc444'] = @{ args = @('--quit-after', '2', '--shot', '0.2', '{shot}', $r444.FullName); expect = @('video via GVG HEVC (software)', '4:4:4 16-bit', 'frames shown') }
}
# Picture size and format changing mid-stream, from the joined conformance streams tests\format_change.py writes
# into build\format_change: played on the GPU (H.264) and in software (HEVC, 4:2:0 to 4:4:4 at 8 to 16 bits),
# and sought into a later part.
$joined = Join-Path $root 'build\format_change'
if (Test-Path "$joined\h264_gpu.264") {
    $scenarios['sizechange'] = @{ args = @('--quit-after', '5', '--shot', '4', '{shot}', "$joined\h264_gpu.264"); expect = @('video via GVG H.264 (D3D11)', 'an IDR changes the picture format', 'frames shown') }
    $scenarios['sizechangeseek'] = @{ args = @('--start', '5', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$joined\h264_gpu.264"); expect = @('video via GVG H.264 (D3D11)', 'frames shown') }
}
if (Test-Path "$joined\h264_mixed.264") { # decoding moves between software (4:2:2, 10-bit parts) and the GPU
    # (the seek decodes the pictures before its target without waiting for the screen: all the moves, however slow
    # playback runs)
    $scenarios['gpuswitch'] = @{ args = @('--quit-after', '5', '--shot', '4', '{shot}', "$joined\h264_mixed.264"); expect = @('decoded on the GPU', 'frames shown') }
    $scenarios['gpuswitchseek'] = @{ args = @('--start', '3', '--quit-after', '2.5', '--shot', '1.5', '{shot}', "$joined\h264_mixed.264"); expect = @('decoded on the GPU', 'decoded in software', 'frames shown') }
}
if (Test-Path "$joined\hevc_sw.bit") {
    $scenarios['sizechangehevc'] = @{ args = @('--start', '9.5', '--quit-after', '4', '--shot', '3', '{shot}', "$joined\hevc_sw.bit"); expect = @('video via GVG HEVC (software)', 'a new sequence changes the picture format', 'frames shown') }
}
if ($VorbisFile) {
    $scenarios['vorbis'] = @{ args = @('--quit-after', '2', '--shot', '1', '{shot}', $VorbisFile); expect = @('audio via GVG Vorbis', 'video none') }
    $scenarios['vorbisseek'] = @{ args = @('--start', '1', '--quit-after', '2', '--shot', '1', '{shot}', $VorbisFile); expect = @('audio via GVG Vorbis', 'video none') }
}

$failed = 0
foreach ($name in $scenarios.Keys) {
    if ($Only -and $Only -notcontains $name) { continue }
    $s = $scenarios[$name]
    $shot = Join-Path $out "$name.png"
    $log = Join-Path $out "$name.log"
    Remove-Item $shot, $log -ErrorAction SilentlyContinue
    $argList = @(if ($Quiet) { '--volume', '0' }) + $s.args | ForEach-Object { $a = if ($_ -eq '{shot}') { $shot } else { $_ }; if ($a -match ' ') { "`"$a`"" } else { $a } }
    $p = Start-Process -FilePath $exe -ArgumentList ($argList -join ' ') -RedirectStandardError $log -PassThru
    $problems = @()
    if (-not $p.WaitForExit(30000)) { $p.Kill(); $problems += 'did not exit' }
    $text = if (Test-Path $log) { Get-Content $log -Raw } else { '' }
    foreach ($e in $s.expect) { if ($text -notlike "*$e*") { $problems += "log lacks '$e'" } }
    if ($text -notlike '*bye*') { $problems += 'no clean shutdown' }
    if (-not (Test-Path $shot)) { $problems += 'no screenshot' }
    $stats = ([regex]::Match($text, 'player: (.*)')).Groups[1].Value
    if ($problems) { $failed++; Write-Host ("FAIL {0,-9} {1}" -f $name, ($problems -join '; ')) -ForegroundColor Red }
    else { Write-Host ("ok   {0,-9} {1}" -f $name, $stats) -ForegroundColor Green }
}
Write-Host "screenshots and logs: $out"
exit $failed
