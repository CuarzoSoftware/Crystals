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
cz_heaven_dep       = dependency('cz-heaven-compositor', fallback:['cz-heaven', 'cz_heaven_compositor_dep'])

executable(
    'cz-crystals',
    sources : run_command('find', './src', '-type', 'f', '-name', '*[.cpp,.c]', check : false).stdout().strip().split('\n'),
    include_directories: ['./src'],
    dependencies : [
        wayland_server_dep,
        libinput_dep,
        cz_louvre_dep,
        cz_core_dep,
        cz_skia_dep,
        cz_ream_dep,
        cz_kay_dep,
        cz_heaven_dep
    ],
    install : true)

# Screenshots and screen recordings from the command line (like macOS's screencapture), through
# Crystals (see src/Capture/CaptureBus.h). Shares the settings' code (no compositor dependencies).
executable(
    'cz-screencapture',
    sources : ['tools/cz-screencapture/main.cpp', 'src/Capture/CaptureSettings.cpp'],
    include_directories: ['./src'],
    dependencies : [dependency(['libsystemd', 'libelogind', 'basu'])],
    install : true)

# The Screenshot app (the toolbar, like ⇧⌘5)
install_data('data/org.cuarzo.Screenshot.desktop', install_dir : get_option('datadir') / 'applications')

# The session launcher and display manager entry are installed by cz-portal
