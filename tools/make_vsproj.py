# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""make_vsproj.py - writes the Visual Studio solution, msvc\\GVG.sln, with a project for each program build.bat builds,
from build.bat's own lists (its gcc lines: the sources, -D defines, entry point, subsystem and libraries), so the
two builds keep the same files. Run it after changing build.bat: py -3 tools\\make_vsproj.py

The settings every project shares are in msvc\\gvg.props (hand-written). Under MSVC every project also gets
src\\chkstk_msvc.asm (the stack probe MSVC's code calls), and those with Windows' picture decoders src\\msvc_guids.c
(COM IDs MinGW's libuuid has but the SDK's libraries don't). What has gvg.rc in it waits for gvgthumb.dll, which that
takes in.
"""
import os, re, sys, uuid

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'msvc')
NS = uuid.UUID('6f1b0b52-4a4e-4c58-9a51-3d0f3b8f6a10')  # project GUIDs from their names, the same every run

SKIP = {}  # programs of build.bat's not to build with Visual Studio: {name: why}
LIB_NAMES = {'d3dcompiler_47': 'd3dcompiler'}  # MinGW's import library names that differ from the SDK's
XML_LICENCE = ('<!-- SPDX-License-Identifier: MIT -->', '<!-- Copyright (c) 2026 Kyle Tucker. See LICENSE. -->')
EXTRA_LIBS = {'wmvoracle': ['strmiids.lib']}  # IID_ICodecAPI: MinGW's libuuid has it, the SDK's strmiids.lib


def gcc_lines():
    text = open(os.path.join(ROOT, 'build.bat'), encoding='utf-8').read()
    text = re.sub(r'\^\s*\n', ' ', text)  # continuation lines
    sets, cmds = {}, []
    for line in text.splitlines():
        line = line.strip()
        m = re.match(r'set (\w+)=(.*)', line, re.I)
        if m:
            sets[m.group(1).upper()] = m.group(2)
        elif line.startswith('gcc '):
            for _ in range(4):  # (variables made of variables)
                line = re.sub(r'%(\w+)%', lambda m: sets.get(m.group(1).upper(), ''), line)
            cmds.append(line)
    return cmds


def parse(cmd):
    t = cmd.split()[1:]
    p = {'sources': [], 'defines': [], 'libs': [], 'dll': False, 'entry': None, 'console': False, 'rc': None}
    i = 0
    while i < len(t):
        a = t[i]
        if a == '-o':
            p['out'] = t[i + 1]
            i += 1
        elif a == '-shared':
            p['dll'] = True
        elif a.startswith('-D'):
            p['defines'].append(a[2:])
        elif a.startswith('-l'):
            lib = a[2:]
            p['libs'].append(LIB_NAMES.get(lib, lib) + '.lib')
        elif a.startswith('-Wl,--entry='):
            p['entry'] = a.split('=', 1)[1]
        elif a == '-Wl,--subsystem,console':
            p['console'] = True
        elif a.endswith('.c'):
            p['sources'].append(a)
        elif a.endswith('_res.o'):  # (build\x_res.o: from res\x.rc)
            p['rc'] = 'res\\' + os.path.basename(a.replace('\\', '/'))[:-6] + '.rc'
        i += 1
    p['name'] = os.path.splitext(os.path.basename(p['out']))[0]
    p['libs'] += EXTRA_LIBS.get(p['name'], [])
    return p


def guid(name):
    return '{%s}' % str(uuid.uuid5(NS, name)).upper()


def esc(s):
    return s.replace('&', '&amp;').replace('<', '&lt;').replace('>', '&gt;')


def rel(path):  # build.bat's paths are from the root; the projects are in msvc\
    return '..\\' + path


def headers_for(name, sources):
    """Headers for the IDE to show: for the player, all in its source folders (with the AV1 decoder's *_tmpl.c files,
    which bitdepth8.c and bitdepth16.c include); for a tool, each source's own header and src\\msvc.h."""
    out = []
    if name == 'gvg':
        for d in sorted(set(os.path.dirname(s) for s in sources)):
            for f in sorted(os.listdir(os.path.join(ROOT, d))):
                if f.endswith('.h') or f.endswith('_tmpl.c'):
                    out.append(os.path.join(d, f))
        return out
    for s in sources:
        h = os.path.splitext(s)[0] + '.h'
        if os.path.exists(os.path.join(ROOT, h)) and h not in out:
            out.append(h)
    return out + ['src\\msvc.h']


def project(p):
    name = p['name']
    sources = list(p['sources'])
    if 'src\\image_wic.c' in sources:  # (the player, its thumbnail DLL, assoctest)
        sources.append('src\\msvc_guids.c')
    base = [os.path.basename(s).lower() for s in sources]
    dup = sorted(set(b for b in base if base.count(b) > 1))
    if dup:
        sys.exit('%s: two sources named %s would share an object file' % (name, ', '.join(dup)))
    asm = ['src\\chkstk_msvc.asm']
    rc = [p['rc']] if p['rc'] else []
    takes_thumbs = rc == ['res\\gvg.rc']
    headers = headers_for(name, sources)
    kind = 'DynamicLibrary' if p['dll'] else 'Application'
    subsystem = 'Console' if p['console'] else 'Windows'
    x = []
    w = x.append
    w('<?xml version="1.0" encoding="utf-8"?>')
    x.extend(XML_LICENCE)
    w('<!-- Written by tools\\make_vsproj.py from build.bat: change build.bat and run that instead of editing this. -->')
    w('<Project DefaultTargets="Build" xmlns="http://schemas.microsoft.com/developer/msbuild/2003">')
    w('  <ItemGroup Label="ProjectConfigurations">')
    for c in ('Debug', 'Release'):
        w('    <ProjectConfiguration Include="%s|x64">' % c)
        w('      <Configuration>%s</Configuration>' % c)
        w('      <Platform>x64</Platform>')
        w('    </ProjectConfiguration>')
    w('  </ItemGroup>')
    w('  <PropertyGroup Label="Globals">')
    w('    <VCProjectVersion>17.0</VCProjectVersion>')
    w('    <ProjectGuid>%s</ProjectGuid>' % guid(name))
    w('    <RootNamespace>%s</RootNamespace>' % name)
    w('    <WindowsTargetPlatformVersion>10.0</WindowsTargetPlatformVersion>')
    w('  </PropertyGroup>')
    w('  <Import Project="$(VCTargetsPath)\\Microsoft.Cpp.Default.props" />')
    w('  <PropertyGroup Label="Configuration">')
    w('    <ConfigurationType>%s</ConfigurationType>' % kind)
    w('    <PlatformToolset>$(DefaultPlatformToolset)</PlatformToolset>')
    w('    <CharacterSet>Unicode</CharacterSet>')
    w('    <UseDebugLibraries>false</UseDebugLibraries>')  # (no C runtime, debug or not: Debug is /Od and symbols)
    w('  </PropertyGroup>')
    w('  <Import Project="$(VCTargetsPath)\\Microsoft.Cpp.props" />')
    w('  <ImportGroup Label="ExtensionSettings">')
    w('    <Import Project="$(VCTargetsPath)\\BuildCustomizations\\masm.props" />')
    w('  </ImportGroup>')
    w('  <ImportGroup Label="PropertySheets">')
    w('    <Import Project="$(UserRootDir)\\Microsoft.Cpp.$(Platform).user.props" '
      'Condition="exists(\'$(UserRootDir)\\Microsoft.Cpp.$(Platform).user.props\')" Label="LocalAppDataPlatform" />')
    w('    <Import Project="gvg.props" />')
    w('  </ImportGroup>')
    w('  <PropertyGroup>')
    w('    <TargetName>%s</TargetName>' % name)
    w('  </PropertyGroup>')
    w('  <ItemDefinitionGroup>')
    if p['defines']:
        w('    <ClCompile>')
        w('      <PreprocessorDefinitions>%s;%%(PreprocessorDefinitions)</PreprocessorDefinitions>' % ';'.join(p['defines']))
        w('    </ClCompile>')
    if takes_thumbs:
        w('    <ResourceCompile>')
        w('      <AdditionalIncludeDirectories>$(OutDir);%(AdditionalIncludeDirectories)</AdditionalIncludeDirectories>')
        w('    </ResourceCompile>')
    w('    <Link>')
    w('      <SubSystem>%s</SubSystem>' % subsystem)
    if p['entry']:
        w('      <EntryPointSymbol>%s</EntryPointSymbol>' % p['entry'])
    w('      <AdditionalDependencies>%s</AdditionalDependencies>' % ';'.join(p['libs']))
    w('    </Link>')
    w('  </ItemDefinitionGroup>')
    w('  <ItemGroup>')
    for s in sources:
        w('    <ClCompile Include="%s" />' % esc(rel(s)))
    w('  </ItemGroup>')
    w('  <ItemGroup>')
    for s in headers:
        w('    <ClInclude Include="%s" />' % esc(rel(s)))
    w('  </ItemGroup>')
    w('  <ItemGroup>')
    for s in asm:
        w('    <MASM Include="%s" />' % esc(rel(s)))
    w('  </ItemGroup>')
    if rc:
        w('  <ItemGroup>')
        for s in rc:
            w('    <ResourceCompile Include="%s" />' % esc(rel(s)))
        w('  </ItemGroup>')
    if takes_thumbs:
        w('  <ItemGroup>')
        w('    <ProjectReference Include="gvgthumb.vcxproj">')
        w('      <Project>%s</Project>' % guid('gvgthumb'))
        w('      <LinkLibraryDependencies>false</LinkLibraryDependencies>')
        w('    </ProjectReference>')
        w('  </ItemGroup>')
    w('  <Import Project="$(VCTargetsPath)\\Microsoft.Cpp.targets" />')
    w('  <ImportGroup Label="ExtensionTargets">')
    w('    <Import Project="$(VCTargetsPath)\\BuildCustomizations\\masm.targets" />')
    w('  </ImportGroup>')
    w('</Project>')

    # The filters file: the IDE's folders, one per source folder
    items = [('ClCompile', s) for s in sources] + [('ClInclude', s) for s in headers] + \
            [('MASM', s) for s in asm] + [('ResourceCompile', s) for s in rc]
    folders = set()
    for _, s in items:
        d = os.path.dirname(s)
        while d:
            folders.add(d)
            d = os.path.dirname(d)
    y = []
    v = y.append
    v('<?xml version="1.0" encoding="utf-8"?>')
    y.extend(XML_LICENCE)
    v('<Project ToolsVersion="4.0" xmlns="http://schemas.microsoft.com/developer/msbuild/2003">')
    v('  <ItemGroup>')
    for d in sorted(folders):
        v('    <Filter Include="%s">' % esc(d))
        v('      <UniqueIdentifier>%s</UniqueIdentifier>' % guid(name + '/' + d))
        v('    </Filter>')
    v('  </ItemGroup>')
    for kind_ in ('ClCompile', 'ClInclude', 'MASM', 'ResourceCompile'):
        group = [s for k, s in items if k == kind_]
        if not group:
            continue
        v('  <ItemGroup>')
        for s in group:
            v('    <%s Include="%s">' % (kind_, esc(rel(s))))
            v('      <Filter>%s</Filter>' % esc(os.path.dirname(s)))
            v('    </%s>' % kind_)
        v('  </ItemGroup>')
    v('</Project>')
    return '\r\n'.join(x) + '\r\n', '\r\n'.join(y) + '\r\n'


def solution(names):
    vc = '{8BC9CEB8-8B4A-11D0-8D11-00A0C91BC942}'  # C++ project type
    folder_type = '{2150E333-8FDC-42A3-9474-1A3956D46DE8}'
    tools = guid('folder:tools')
    x = ['', 'Microsoft Visual Studio Solution File, Format Version 12.00', '# Visual Studio Version 17',
         '# SPDX-License-Identifier: MIT', '# Copyright (c) 2026 Kyle Tucker. See LICENSE.',
         'VisualStudioVersion = 17.0.31903.59', 'MinimumVisualStudioVersion = 10.0.40219.1']
    for n in names:
        x.append('Project("%s") = "%s", "%s.vcxproj", "%s"' % (vc, n, n, guid(n)))
        x.append('EndProject')
    x.append('Project("%s") = "tools", "tools", "%s"' % (folder_type, tools))
    x.append('EndProject')
    x.append('Global')
    x.append('\tGlobalSection(SolutionConfigurationPlatforms) = preSolution')
    for c in ('Debug', 'Release'):
        x.append('\t\t%s|x64 = %s|x64' % (c, c))
    x.append('\tEndGlobalSection')
    x.append('\tGlobalSection(ProjectConfigurationPlatforms) = postSolution')
    for n in names:
        for c in ('Debug', 'Release'):
            x.append('\t\t%s.%s|x64.ActiveCfg = %s|x64' % (guid(n), c, c))
            x.append('\t\t%s.%s|x64.Build.0 = %s|x64' % (guid(n), c, c))
    x.append('\tEndGlobalSection')
    x.append('\tGlobalSection(SolutionProperties) = preSolution')
    x.append('\t\tHideSolutionNode = FALSE')
    x.append('\tEndGlobalSection')
    x.append('\tGlobalSection(NestedProjects) = preSolution')
    for n in names:
        if n not in ('gvg', 'gvgthumb'):
            x.append('\t\t%s = %s' % (guid(n), tools))
    x.append('\tEndGlobalSection')
    x.append('\tGlobalSection(ExtensibilityGlobals) = postSolution')
    x.append('\t\tSolutionGuid = %s' % guid('solution:GVG'))
    x.append('\tEndGlobalSection')
    x.append('EndGlobal')
    return '﻿' + '\r\n'.join(x) + '\r\n'


def write(path, text):
    with open(path, 'w', encoding='utf-8', newline='') as f:
        f.write(text)


def main():
    projects = [parse(c) for c in gcc_lines()]
    names = []
    for p in projects:
        if p['name'] in SKIP:
            print('%-14s skipped (%s)' % (p['name'], SKIP[p['name']]))
            continue
        proj, filters = project(p)
        write(os.path.join(OUT, p['name'] + '.vcxproj'), proj)
        write(os.path.join(OUT, p['name'] + '.vcxproj.filters'), filters)
        names.append(p['name'])
        print('%-14s %3d sources%s' % (p['name'], len(p['sources']), ', ' + ' '.join(p['defines']) if p['defines'] else ''))
    write(os.path.join(OUT, 'GVG.sln'), solution(names))
    print('wrote msvc\\GVG.sln')


if __name__ == '__main__':
    main()
