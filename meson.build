project(
    'cz-crystals',
    'c', 'cpp',
    version : '0.1.0',
    meson_version: '>= 0.60.0',
    default_options: [
        'warning_level=2',
        'cpp_std=c++20',
    ]
)

wayland_server_dep  = dependency('wayland-server')
libinput_dep        = dependency('libinput')
cz_louvre_dep       = dependency('cz-louvre', fallback:['cz-louvre', 'cz_louvre_dep'])
cz_core_dep         = dependency('cz-core', fallback:['cz-core', 'cz_core_dep'])
cz_skia_dep         = dependency('cz-skia', fallback:['cz-skia', 'cz_skia_dep'], include_type: 'system')
cz_ream_dep         = dependency('cz-ream', fallback:['cz-ream', 'cz_ream_dep'])
cz_kay_dep          = dependency('cz-kay', fallback:['cz-kay', 'cz_kay_dep'])
cz_xdgkit_dep       = dependency('cz-xdgkit', fallback:['cz-xdgkit', 'cz_xdgkit_dep']) # The user's folders, file URIs
cz_settings_dep     = dependency('cz-settings', fallback:['cz-settings', 'cz_settings_dep'], default_options:['with_settings=false']) # The settings files (only the library)
cz_heaven_dep       = dependency('cz-heaven-compositor', fallback:['cz-heaven', 'cz_heaven_compositor_dep'])

executable(
    'cz-crystals',
    sources : run_command('find', './src', '-type', 'f', '-name', '*[.cpp,.c]', check : false).stdout().strip().split('\n'),
    include_directories: ['./src'],
    # The desktop's own programs, which can capture the screen (see src/Core/CaptureManager.h)
    cpp_args: [
        '-DCRYSTALS_BINDIR="' + get_option('prefix') / get_option('bindir') + '"',
        '-DCRYSTALS_LIBEXECDIR="' + get_option('prefix') / get_option('libexecdir') + '"',
    ],
    dependencies : [
        wayland_server_dep,
        libinput_dep,
        cz_louvre_dep,
        cz_core_dep,
        cz_skia_dep,
        cz_ream_dep,
        cz_kay_dep,
        cz_xdgkit_dep,
        cz_settings_dep,
        cz_heaven_dep
    ],
    install : true)

# Screenshots and screen recordings from the command line (like macOS's screencapture), through
# Crystals (see src/Capture/CaptureBus.h). Shares the settings' code (no compositor dependencies).
executable(
    'cz-screencapture',
    sources : ['tools/cz-screencapture/main.cpp', 'src/Capture/CaptureSettings.cpp'],
    include_directories: ['./src'],
    dependencies : [cz_core_dep, cz_xdgkit_dep, dependency(['libsystemd', 'libelogind', 'basu'])],
    install : true)

# Screen recordings (⇧⌘5, cz-screencapture -v): a client of the screen capture protocol
# (ext-image-copy-capture-v1), so Crystals only copies what changed on the GPU, into its buffers. It
# encodes them with the most efficient encoder that works (see tools/cz-screenrecord/Encoders.h).
# Optional: without FFmpeg's libraries, recordings aren't available
screenrecord_deps = [
    dependency('wayland-client', required : false),
    dependency('gbm', required : false),
    dependency('egl', required : false),
    dependency('glesv2', required : false),
    dependency('libdrm', required : false),
    dependency('libavcodec', required : false),
    dependency('libavformat', required : false),
    dependency('libavfilter', required : false),
    dependency('libavdevice', required : false),
    dependency('libavutil', required : false),
    dependency('libswscale', required : false),
    dependency('libswresample', required : false),
]

# NVENC through CUDA (nv-codec-headers: headers only, CUDA is loaded at runtime). Optional
screenrecord_nvenc = dependency('ffnvcodec', required : false)

screenrecord_ok = true

foreach dep : screenrecord_deps
    if not dep.found()
        screenrecord_ok = false
    endif
endforeach

if screenrecord_ok
    wayland_scanner = find_program(dependency('wayland-scanner', native : true).get_variable(pkgconfig : 'wayland_scanner'))
    protocols_dir = dependency('cz-protocols', fallback : ['cz-protocols', 'cz_protocols_dep']).get_variable('pkgdatadir')
    screenrecord_protocols = []

    foreach xml : ['ext-foreign-toplevel-list-v1', 'ext-image-capture-source-v1', 'ext-image-copy-capture-v1', 'linux-dmabuf-v1']
        screenrecord_protocols += custom_target(xml + '-client-header',
            input : protocols_dir / (xml + '.xml'),
            output : xml + '-client-protocol.h',
            command : [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'])
        screenrecord_protocols += custom_target(xml + '-client-code',
            input : protocols_dir / (xml + '.xml'),
            output : xml + '-client-protocol.c',
            command : [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'])
    endforeach

    screenrecord_args = []

    if screenrecord_nvenc.found()
        screenrecord_deps += screenrecord_nvenc
        screenrecord_args += '-DCZ_SCREENRECORD_NVENC'
    endif

    executable(
        'cz-screenrecord',
        sources : files(
            'tools/cz-screenrecord/main.cpp',
            'tools/cz-screenrecord/Capture.cpp',
            'tools/cz-screenrecord/Encoders.cpp',
            'tools/cz-screenrecord/NvencEncoder.cpp',
            'tools/cz-screenrecord/VaapiEncoder.cpp',
            'tools/cz-screenrecord/CpuEncoder.cpp',
            'tools/cz-screenrecord/Muxer.cpp',
        ) + screenrecord_protocols,
        cpp_args : screenrecord_args,
        dependencies : screenrecord_deps + [dependency('threads'), meson.get_compiler('cpp').find_library('dl', required : false)],
        install : true)
else
    warning('FFmpeg\'s libraries (libavcodec, libavformat, libavfilter, libavdevice, libswscale, libswresample), GBM or EGL not found: cz-screenrecord (screen recordings) will not be built')
endif

# The Screenshot app (the toolbar, like ⇧⌘5)
install_data('data/org.cuarzo.Screenshot.desktop', install_dir : get_option('datadir') / 'applications')

# Cuarzo's interface sounds (the "cuarzo" sound theme), played
# through PlayInterfaceSound (see SoundSettings) by Crystals and the shell (e.g. Mail, the dock)
install_data('data/sounds/cuarzo/index.theme', install_dir : get_option('datadir') / 'sounds' / 'cuarzo')
install_data('data/sounds/cuarzo/stereo/mail-sent.oga', 'data/sounds/cuarzo/stereo/trash-add.oga',
             'data/sounds/cuarzo/stereo/trash-empty.oga', 'data/sounds/cuarzo/stereo/dock-poof.oga',
             install_dir : get_option('datadir') / 'sounds' / 'cuarzo' / 'stereo')

# The session launcher and display manager entry are installed by cz-portal
