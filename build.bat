@echo off
rem SPDX-License-Identifier: MIT
rem Copyright (c) 2026 Kyle Tucker. See LICENSE.
rem Builds GVG Player with MinGW-w64 GCC and no C runtime.
rem   build          optimised build   -> build\gvg.exe
rem   build debug    with symbols, -O0 -> build\gvg.exe
setlocal
cd /d "%~dp0"
if not exist build mkdir build

set OPT=-O3 -s
if /i "%1"=="debug" set OPT=-O0 -g

rem -nostdlib/-nostartfiles: link nothing but what we list (no CRT, no libgcc).
rem -fno-tree-loop-distribute-patterns: stop GCC from turning our own
rem   memset/memcpy loops back into calls to memset/memcpy.
set CFLAGS=-std=gnu11 %OPT% -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers ^
 -fno-stack-protector -fno-math-errno -fno-tree-loop-distribute-patterns -fno-ident -ffunction-sections
set LDFLAGS=-nostdlib -nostartfiles -Wl,--entry=gvg_entry -Wl,--subsystem,windows -Wl,--gc-sections -Wl,-Map=build/gvg.map
set LIBS=-lkernel32 -luser32 -lgdi32 -lshell32 -lole32 -lcomdlg32 -ldwmapi -ladvapi32 -ld3d11 -ldxgi -ld3dcompiler_47 ^
 -lmfplat -lmfreadwrite -lmfuuid -ldxguid -luuid -lavrt -lshlwapi -ld2d1

set SRC=src\main.c src\player.c src\render.c src\audio_out.c src\media.c src\media_mf.c ^
 src\vdec.c src\media_hevc.c src\media_h264.c src\media_vp9.c src\media_vp8.c src\media_av1.c src\vp8.c src\vp9.c src\vp9_block.c src\vp9_recon.c src\vp9_lf.c src\media_track.c src\demux.c src\dvd.c src\mkv.c src\inflate.c src\aac.c src\sbr.c src\ps.c src\media_mp3.c src\mp3.c src\media_pcm.c src\pcm.c src\media_flac.c src\flac.c src\media_ac3.c src\ac3.c src\dts.c src\media_mpeg2.c src\mpeg2.c src\media_vc1.c src\vc1.c src\media_wmv8.c src\wmv8.c src\wmv8x8.c src\media_dv.c src\dv.c src\media_vc3.c src\vc3.c src\media_prores.c src\prores.c src\media_mpeg4.c src\mpeg4.c src\media_mjpeg.c src\media_theora.c src\theora.c src\media_h263.c src\h263.c src\mpegsys.c src\asf.c src\avi.c src\flv.c src\mxf.c src\wma.c src\wmapro.c src\wmall.c src\wmavoice.c src\media_ogg.c src\ogg.c src\opus.c src\silk.c src\celt.c src\vorbis.c src\mdct.c src\h264.c src\h264_sw.c src\h264_sw_syntax.c src\h264_sw_pred.c src\h264_sw_tr.c src\h264_sw_filter.c src\hevc.c src\mp4.c src\hevc_sw.c src\hevc_sw_pred.c src\hevc_sw_tr.c src\hevc_sw_filter.c src\hevc_sw_mt.c src\swpool.c ^
 src\av1\bitdepth16.c src\av1\bitdepth8.c src\av1\cdf.c src\av1\cpu.c src\av1\ctx.c src\av1\data.c ^
 src\av1\decode.c src\av1\dequant_tables.c src\av1\getbits.c src\av1\intra_edge.c src\av1\itx_1d.c ^
 src\av1\lf_mask.c src\av1\lib.c src\av1\log.c src\av1\mem.c src\av1\msac.c src\av1\obu.c src\av1\pal.c ^
 src\av1\picture.c src\av1\qm.c src\av1\ref.c src\av1\refmvs.c src\av1\scan.c src\av1\tables.c ^
 src\av1\thread_task.c src\av1\thread_win32.c src\av1\warpmv.c src\av1\wedge.c src\av1\x86_cdef.c src\av1\x86_mc.c src\av1\x86_lf.c ^
 src\av1\x86_itx.c src\av1\x86_lr.c src\av1\x86_ipred.c src\av1\x86_comp.c src\av1\x86_fg.c ^
 src\tags.c src\image.c src\image_wic.c src\png.c src\jpeg.c src\gif.c src\webp.c src\heif.c src\heifseq.c src\hevc_still.c src\bmp.c src\tiff.c src\icc.c src\gainmap.c src\raster.c src\pnm.c src\qoi.c src\tga.c src\radiance.c src\dds.c src\psd.c src\exr.c src\svg.c src\svgstyle.c src\svgtext.c src\svgfont.c src\svgface.c src\svggeom.c src\svgtree.c src\svgeffect.c src\svgfilter.c src\svgpicture.c src\svgembed.c src\svgproc.c src\model.c src\cdt.c src\stl.c src\obj.c src\zip.c src\xml.c src\threemf.c src\fbx.c src\fbx_tree.c src\nurbs.c src\glyphs.c src\dxf.c src\dxf_text.c src\step.c src\step_geom.c src\step_face.c src\modelview.c src\modelcut.c src\modelmeasure.c src\modelshapes.c src\shells.c src\forms.c src\thumbpic.c src\folder.c src\spectrum.c src\nowplaying.c src\subs.c src\subrender.c src\picsub.c src\compare.c src\assoc.c src\rt.c

rem File Explorer's thumbnails of 3D models and of pictures Windows has none for: a DLL that goes into gvg.exe as a
rem resource (res\gvg.rc), which writes it out when it registers (src\assoc.c). So it comes first.
windres res\gvgthumb.rc -O coff -o build\gvgthumb_res.o
if errorlevel 1 exit /b 1
gcc %CFLAGS% -DGVG_THUMBS -shared src\thumbs.c src\thumbpic.c src\svgproc.c src\raster.c src\pnm.c src\qoi.c src\tga.c src\radiance.c src\dds.c src\psd.c src\exr.c src\modelview.c src\modelcut.c src\modelmeasure.c src\modelshapes.c src\shells.c src\forms.c src\model.c src\cdt.c src\stl.c src\obj.c src\zip.c src\xml.c src\threemf.c src\fbx.c src\fbx_tree.c src\nurbs.c src\glyphs.c src\dxf.c src\dxf_text.c src\step.c src\step_geom.c src\step_face.c src\inflate.c src\image_wic.c src\render.c src\icc.c src\gainmap.c src\jpeg.c src\rt.c build\gvgthumb_res.o -o build\gvgthumb.dll -nostdlib -nostartfiles ^
 -Wl,--entry=DllEntry -Wl,--gc-sections -lkernel32 -luser32 -lgdi32 -lole32 -ladvapi32 -ld3d11 -ldxgi -ld3dcompiler_47 -ldxguid -luuid
if errorlevel 1 exit /b 1
echo built build\gvgthumb.dll

rem The icon, the version information and that DLL (res\gvg.ico comes from tools\make_icon.py).
windres res\gvg.rc -I build -O coff -o build\gvg_res.o
if errorlevel 1 exit /b 1

gcc %CFLAGS% %SRC% build\gvg_res.o -o build\gvg.exe %LDFLAGS% %LIBS%
if errorlevel 1 exit /b 1
echo built build\gvg.exe

rem Test clip generator (console app, also CRT-free).
gcc %CFLAGS% tools\mktestvid.c src\rt.c -o build\mktestvid.exe -nostdlib -nostartfiles ^
 -Wl,--entry=mk_entry -Wl,--subsystem,console -Wl,--gc-sections ^
 -lkernel32 -luser32 -lgdi32 -lshell32 -lole32 -lmfplat -lmf -lmfreadwrite -lmfuuid -luuid
if errorlevel 1 exit /b 1
echo built build\mktestvid.exe

rem src\assoc.c (--register, --install) on a registry and a Program Files of its own, for tests\assoc_check.py
gcc %CFLAGS% tests\assoctest.c src\image_wic.c src\rt.c build\gvg_res.o -o build\assoctest.exe -nostdlib -nostartfiles ^
 -Wl,--entry=at_entry -Wl,--subsystem,console -Wl,--gc-sections -lkernel32 -luser32 -lshell32 -lole32 -ladvapi32 -luuid
if errorlevel 1 exit /b 1
echo built build\assoctest.exe

rem Windows' WMA decoder as an oracle for the probes in tools\wmaprobe (a DLL
rem their Python scripts load; not part of the player).
gcc %CFLAGS% -shared tools\wmaprobe\oracle.c src\rt.c -o build\wmaoracle.dll -nostdlib -nostartfiles ^
 -Wl,--entry=DllEntry -Wl,--gc-sections -lkernel32 -luser32 -lole32 -lmfplat -lmf -lmfreadwrite -lmfuuid -luuid
if errorlevel 1 exit /b 1
echo built build\wmaoracle.dll
rem GVG's WMA Pro decoder as a DLL, for the same scripts to check it against Windows' decoder
gcc %CFLAGS% -shared tools\wmaprobe\wmaprotest.c src\wmapro.c src\mdct.c src\rt.c -o build\wmaprotest.dll ^
 -nostdlib -nostartfiles -Wl,--entry=DllEntry -Wl,--gc-sections -lkernel32 -luser32
if errorlevel 1 exit /b 1
echo built build\wmaprotest.dll
rem GVG's WMA Lossless decoder as a DLL, likewise
gcc %CFLAGS% -shared tools\wmaprobe\wmalltest.c src\wmall.c src\rt.c -o build\wmalltest.dll ^
 -nostdlib -nostartfiles -Wl,--entry=DllEntry -Wl,--gc-sections -lkernel32 -luser32
if errorlevel 1 exit /b 1
echo built build\wmalltest.dll
rem GVG's WMA Voice decoder as a DLL, likewise
gcc %CFLAGS% -DWMAVOICE_PROBES -shared tools\wmaprobe\wmavoicetest.c src\wmavoice.c src\rt.c -o build\wmavoicetest.dll ^
 -nostdlib -nostartfiles -Wl,--entry=DllEntry -Wl,--gc-sections -lkernel32 -luser32
if errorlevel 1 exit /b 1
echo built build\wmavoicetest.dll
rem Windows' WMV encoders and decoder as an oracle for the probes in tools\wmvprobe
gcc %CFLAGS% -shared tools\wmvprobe\wmvoracle.c src\rt.c -o build\wmvoracle.dll -nostdlib -nostartfiles ^
 -Wl,--entry=DllEntry -Wl,--gc-sections -lkernel32 -luser32 -lole32 -loleaut32 -lmfplat -lmf -lmfuuid -luuid
if errorlevel 1 exit /b 1
echo built build\wmvoracle.dll
rem GVG's WMV 9 decoder as a DLL, for the same scripts
gcc %CFLAGS% -DVC1_PROBES -shared tools\wmvprobe\vc1test.c src\vc1.c src\rt.c -o build\vc1test.dll ^
 -nostdlib -nostartfiles -Wl,--entry=DllEntry -Wl,--gc-sections -lkernel32 -luser32
if errorlevel 1 exit /b 1
echo built build\vc1test.dll
rem GVG's WMV 7 and 8 decoder as a DLL, for the scripts in tools\wmv8probe
gcc %CFLAGS% -shared tools\wmv8probe\wmv8test.c src\wmv8.c src\wmv8x8.c src\rt.c -o build\wmv8test.dll ^
 -nostdlib -nostartfiles -Wl,--entry=DllEntry -Wl,--gc-sections -lkernel32 -luser32
if errorlevel 1 exit /b 1
echo built build\wmv8test.dll
rem GVG's DV decoder as a DLL, for the scripts in tools\dvprobe
gcc %CFLAGS% -shared tools\dvprobe\dvtest.c src\dv.c src\rt.c -o build\dvtest.dll ^
 -nostdlib -nostartfiles -Wl,--entry=DllEntry -Wl,--gc-sections -lkernel32 -luser32
if errorlevel 1 exit /b 1
echo built build\dvtest.dll
rem GVG's VC-3 decoder as a DLL, for tests\vc3_conformance.py and tests\vc3_samples.py
gcc %CFLAGS% -DVC3_TEST -shared tools\vc3test\vc3test.c src\vc3.c src\rt.c -o build\vc3test.dll ^
 -nostdlib -nostartfiles -Wl,--entry=DllEntry -Wl,--gc-sections -lkernel32 -luser32
if errorlevel 1 exit /b 1
echo built build\vc3test.dll
rem GVG's ProRes decoder as a DLL, for tests\prores_check.py
gcc %CFLAGS% -DPRORES_TEST -shared tools\prorestest\prorestest.c src\prores.c src\rt.c -o build\prorestest.dll ^
 -nostdlib -nostartfiles -Wl,--entry=DllEntry -Wl,--gc-sections -lkernel32 -luser32
if errorlevel 1 exit /b 1
echo built build\prorestest.dll
rem GVG's MPEG-4 Part 2 decoder as a DLL, for the scripts in tools\mp4vprobe
gcc %CFLAGS% -shared tools\mp4vprobe\mp4vtest.c src\mpeg4.c src\rt.c -o build\mp4vtest.dll ^
 -nostdlib -nostartfiles -Wl,--entry=DllEntry -Wl,--gc-sections -lkernel32 -luser32
if errorlevel 1 exit /b 1
echo built build\mp4vtest.dll
rem GVG's H.263 decoder as a DLL, for tests\h263_check.py
gcc %CFLAGS% -shared tests\h263test.c src\h263.c src\rt.c -o build\h263test.dll ^
 -nostdlib -nostartfiles -Wl,--entry=DllEntry -Wl,--gc-sections -lkernel32 -luser32
if errorlevel 1 exit /b 1
echo built build\h263test.dll
rem GVG's DEFLATE decoder as a DLL, for tools\inflatetest\check.py
gcc %CFLAGS% -shared tools\inflatetest\inflatetest.c src\inflate.c src\rt.c -o build\inflatetest.dll ^
 -nostdlib -nostartfiles -Wl,--entry=DllEntry -Wl,--gc-sections -lkernel32 -luser32
if errorlevel 1 exit /b 1
echo built build\inflatetest.dll
rem GVG's picture subtitle decoders as a DLL, for tools\picsubtest\fuzz.py
gcc %CFLAGS% -shared tools\picsubtest\picsubtest.c src\picsub.c src\rt.c -o build\picsubtest.dll ^
 -nostdlib -nostartfiles -Wl,--entry=DllEntry -Wl,--gc-sections -lkernel32 -luser32
if errorlevel 1 exit /b 1
echo built build\picsubtest.dll
rem The AV1 decoder's DSP functions in C and in our SIMD, for tools\av1simd\check.py
gcc %CFLAGS% -shared tools\av1simd\av1simdtest.c tools\av1simd\dsp8.c tools\av1simd\dsp16.c src\av1\x86_itx.c ^
 src\av1\x86_cdef.c src\av1\x86_mc.c src\av1\x86_lf.c src\av1\x86_lr.c src\av1\x86_ipred.c src\av1\x86_comp.c src\av1\x86_fg.c src\av1\itx_1d.c src\av1\scan.c ^
 src\av1\tables.c src\av1\cpu.c src\av1\thread_win32.c src\rt.c -o build\av1simdtest.dll ^
 -nostdlib -nostartfiles -Wl,--entry=DllEntry -Wl,--gc-sections -lkernel32 -luser32
if errorlevel 1 exit /b 1
echo built build\av1simdtest.dll
rem Windows' AAC decoder (HE-AAC v1/v2) as an oracle for the probes in tools\aacprobe
gcc %CFLAGS% -shared tools\aacprobe\aacoracle.c src\rt.c -o build\aacoracle.dll -nostdlib -nostartfiles ^
 -Wl,--entry=DllEntry -Wl,--gc-sections -lkernel32 -luser32 -lole32 -lmfplat -lmfuuid -luuid
if errorlevel 1 exit /b 1
echo built build\aacoracle.dll
rem GVG's AAC decoder (with SBR and PS) as a DLL, for the same scripts; SBR_PROBES adds the hooks they set
rem the code tables and gain constants through
gcc %CFLAGS% -DSBR_PROBES -shared tools\aacprobe\aactest.c src\aac.c src\sbr.c src\ps.c src\rt.c -o build\aactest.dll ^
 -nostdlib -nostartfiles -Wl,--entry=DllEntry -Wl,--gc-sections -lkernel32 -luser32
if errorlevel 1 exit /b 1
echo built build\aactest.dll
