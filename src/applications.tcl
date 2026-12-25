# Discover freedesktop launchers in the system and per-user application folders.
# An Exec line is an argument vector. It is never passed through a shell.
proc desktopArgs {line name path icon} {
    set args {}; set word ""; set quoted 0; set escaped 0; set started 0
    foreach char [split $line ""] {
        if {$escaped} {append word $char; set escaped 0; set started 1; continue}
        if {$char eq "\\"} {set escaped 1; continue}
        if {$char eq "\""} {set quoted [expr {!$quoted}]; set started 1; continue}
        if {[string is space $char] && !$quoted} {
            if {$started} {lappend args $word; set word ""; set started 0}
        } else {append word $char; set started 1}
    }
    if {$quoted || $escaped} {return {}}
    if {$started} {lappend args $word}
    set result {}
    foreach arg $args {
        switch -- $arg {
            %f - %F - %u - %U {}
            %i {if {$icon ne ""} {lappend result --icon $icon}}
            default {lappend result [string map [list %% % %c $name %k $path] $arg]}
        }
    }
    return $result
}
proc reloadCatalog {} {
    global catalog launchers classMap
    set catalog [dict create files Файлы terminal Терминал settings Параметры]
    set launchers {}; set classMap {}
    set folders {/usr/local/share/applications /usr/share/applications}
    set seen {}
    foreach folder [linsert $folders 0 [file join $::env(HOME) .local share applications]] {
        foreach path [lsort [glob -nocomplain -directory $folder *.desktop]] {
            set key [file rootname [file tail $path]]
            if {$key in $seen || [dict exists $catalog $key]} continue
            lappend seen $key
            if {[catch {open $path r} f]} continue
            try {
                fconfigure $f -encoding utf-8
                set data {}; set group ""
                while {[gets $f line]>=0} {
                    if {[regexp {^\[([^]]+)\]} $line -> group]} continue
                    if {$group eq "Desktop Entry" && [regexp {^([^=]+)=(.*)$} $line -> k v]} {dict set data $k $v}
                }
            } finally {close $f}
            if {![dict exists $data Exec] || ![dict exists $data Name] || ![dict exists $data Type] || [dict get $data Type] ne "Application"} continue
            if {([dict exists $data Hidden] && [string equal -nocase [dict get $data Hidden] true]) ||
                ([dict exists $data NoDisplay] && [string equal -nocase [dict get $data NoDisplay] true])} continue
            set name [dict get $data Name]
            if {[dict exists $data {Name[ru]}]} {set name [dict get $data {Name[ru]}]}
            set icon [expr {[dict exists $data Icon] ? [dict get $data Icon] : ""}]
            set argv [desktopArgs [dict get $data Exec] $name $path $icon]
            if {![llength $argv] || [auto_execok [lindex $argv 0]] eq ""} continue
            if {[dict exists $data Terminal] && [string equal -nocase [dict get $data Terminal] true]} {set argv [list xterm -e {*}$argv]}
            dict set catalog $key $name
            set directory [expr {[dict exists $data Path] ? [dict get $data Path] : ""}]
            set directory [string map [list {\s} " " {\t} "\t" {\n} "\n" {\r} "\r" {\\} "\\"] $directory]
            dict set launchers $key [list $directory $argv]
            dict set classMap [string tolower $key] $key
            if {[dict exists $data StartupWMClass]} {dict set classMap [string tolower [dict get $data StartupWMClass]] $key}
        }
    }
}
