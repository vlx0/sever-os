package require Tk
tk appname SeverDesktop
encoding system utf-8
set ink #18373c
set muted #536e70
set bg #f5f8f4
set barcolor #e8efea
set activeColor #bddece
option add *Font {{DejaVu Sans} 10}
option add *Menu.font {{DejaVu Sans} 10}
set sw [winfo screenwidth .]
set sh [winfo screenheight .]
set barH 54
set pinned {files terminal}
set order {files terminal settings}
set layout us
set quiet 0
set events {}
set popup ""
set windows {}
set activeId 0
set space 0
source /etc/sever/applications.tcl
reloadCatalog
set pref [file join $env(HOME) .config sever panel]
if {![catch {
    set ch [open $pref r]
    try {set raw [read $ch]} finally {close $ch}
    dict size $raw
}]} {
    foreach key {pinned order} {
        if {[dict exists $raw $key] && ![catch {llength [dict get $raw $key]}]} {set $key [dict get $raw $key]}
    }
    foreach app $pinned {if {$app ni $order} {lappend order $app}}
    if {[dict exists $raw layout] && [dict get $raw layout] in {us ru}} {set layout [dict get $raw layout]}
    if {[dict exists $raw quiet] && [string is boolean -strict [dict get $raw quiet]]} {set quiet [expr {!![dict get $raw quiet]}]}
}
proc savePrefs {args} {
    global pinned order layout quiet pref
    set values [dict merge [dict create pinned $pinned order $order layout $layout quiet $quiet] $args]
    if {[catch {
        if {[file isdirectory $pref]} {error "Settings path is a directory"}
        set ch [file tempfile tmp [file join [file dirname $pref] .panel-XXXXXX]]
        try {puts $ch $values} finally {close $ch}
        file rename -force -- $tmp $pref
    } detail]} {
        if {[info exists tmp]} {catch {file delete -- $tmp}}
        notify "Не удалось сохранить настройки панели. Проверьте место и доступ к диску." settings "" 1
        return 0
    }
    dict for {key value} $args {set ::$key $value}
    return 1
}
foreach icon {start files terminal settings desks bell} {
    image create photo icon_$icon -file /share/$icon.png
}
image create photo wallpaper -file /share/wall.png
wm overrideredirect . 1
wm geometry . ${sw}x${sh}+0+0
canvas .wall -bg #21404b -bd 0 -highlightthickness 0
pack .wall -fill both -expand 1
.wall create image 0 0 -anchor nw -image wallpaper
.wall create image 49 38 -image icon_files -tags home
.wall create text 49 67 -text "Файлы" -fill white -font {{DejaVu Sans} 10} -tags home
.wall bind home <Double-Button-1> {launch files}
bind .wall <Button-1> {dismiss; focus -force .wall}
bind .wall <space> {toggle start; break}
bind .wall <Key-f> {launch files}
bind .wall <Key-t> {launch terminal}
bind .wall <Button-3> {desktopMenu %X %Y}
proc desktopMenu {x y} {
    dismiss
    catch {destroy .deskMenu}
    menu .deskMenu -tearoff 0
    .deskMenu add command -label "Файлы" -command {launch files}
    .deskMenu add command -label "Терминал" -command {launch terminal}
    .deskMenu add command -label "Параметры рабочего стола" -command {launch settings}
    tk_popup .deskMenu $x $y
}

proc launch {app} {
    global env
    dismiss
    switch -- $app {
        files {exec wish8.6 /etc/sever/files.tcl -name severfiles &}
        terminal {exec xterm -name severterm -class SeverTerm -title Bash -u8 -fa "DejaVu Sans Mono" -fs 11 -bg "#172d34" -fg "#e6efe6" -cr "#a9d1b0" -geometry 70x19+285+205 -e /bin/bash --noprofile --rcfile /etc/bashrc -i &}
        settings {settingsWindow}
        default {
            if {![dict exists $::launchers $app]} return
            lassign [dict get $::launchers $app] directory argv
            set previous [pwd]
            try {
                if {$directory ne ""} {cd $directory}
                exec {*}$argv &
            } on error {message options} {
                notify "Не удалось открыть [appName $app]: $message" "" "" 1
            } finally {cd $previous}
        }
    }
}
proc appName {key} {
    global catalog
    return [expr {[dict exists $catalog $key] ? [dict get $catalog $key] : $key}]
}
proc appIcon {key} {
    return [expr {[lsearch -exact [image names] icon_$key]>=0 ? "icon_$key" : "icon_desks"}]
}
proc systemProp {name} {
    if {[catch {exec xprop -root $name} value]} {return ""}
    return $value
}
proc collectWindows {} {
    global windows activeId space popup
    set before [list $windows $activeId $space]
    set windows {}
    if {![catch {exec wmctrl -u -lx} rows]} {
        foreach row [split $rows "\n"] {
            if {![regexp {^(0x[[:xdigit:]]+)\s+(-?[0-9]+)\s+(.+?\.\S+)\s+\S+\s*(.*)$} $row -> id desk class title]} continue
            set class [string tolower $class]
            if {[string match "*severfiles*" $class]} {set app files
            } elseif {[string match "*severterm*" $class]} {set app terminal
            } elseif {$title eq "Параметры Севера"} {set app settings
            } elseif {$title in {SeverPanel SeverDesktop SeverPopup} || $desk<0} {continue
            } else {
                set app [lindex [split $class .] end]
                if {[dict exists $::classMap $app]} {set app [dict get $::classMap $app]}
            }
            scan $id %x number
            dict lappend windows $app [list $number $title $desk]
        }
    }
    if {[regexp {0x([[:xdigit:]]+)} [systemProp _NET_ACTIVE_WINDOW] -> hex]} {scan $hex %x activeId} else {set activeId 0}
    if {[regexp {= ([0-9]+)} [systemProp _NET_CURRENT_DESKTOP] -> desktop]} {set space $desktop}
    if {$before ne [list $windows $activeId $space]} {drawPanel}
}
proc watchWM {} {
    set ch [open "|xprop -spy -root _NET_CLIENT_LIST _NET_ACTIVE_WINDOW _NET_CURRENT_DESKTOP _NET_CLIENT_LIST_STACKING" r]
    fconfigure $ch -blocking 0 -buffering line
    fileevent $ch readable [list wmChanged $ch]
}
proc wmChanged {ch} {
    global refreshTimer
    if {[eof $ch]} {catch {close $ch}; after 1500 watchWM; return}
    while {[gets $ch line]>=0} {}
    if {[info exists refreshTimer]} {after cancel $refreshTimer}
    set refreshTimer [after 65 collectWindows]
}
proc appClick {app x y} {
    global windows activeId
    dismiss
    if {![dict exists $windows $app]} {launch $app; return}
    set list [dict get $windows $app]
    if {[llength $list]>1} {appMenu $app $x $y; return}
    set id [lindex $list 0 0]
    if {$activeId==$id} {catch {exec xdotool windowminimize $id}} else {catch {exec wmctrl -ia [format 0x%x $id]}}
}
proc pin {app} {
    global pinned order
    set i [lsearch -exact $pinned $app]
    set newOrder $order
    if {$i<0} {
        set newPinned [linsert $pinned end $app]
        if {$app ni $order} {lappend newOrder $app}
    } else {set newPinned [lreplace $pinned $i $i]}
    if {[savePrefs pinned $newPinned order $newOrder]} {drawPanel}
}
proc appMenu {app x y} {
    global windows pinned catalog
    dismiss
    catch {destroy .tasks}
    menu .tasks -tearoff 0 -bg #f5f8f4 -fg #18373c -activebackground #d5e7dc
    if {[dict exists $windows $app]} {
        foreach record [dict get $windows $app] {
            lassign $record id title desk
            .tasks add command -label "$title   ·   [expr {$desk+1}]" -command [list exec wmctrl -ia [format 0x%x $id]]
        }
        .tasks add separator
    }
    if {[dict exists $catalog $app]} {
        .tasks add command -label "Открыть окно" -command [list launch $app]
    }
    if {$app in $pinned || [dict exists $catalog $app]} {
        .tasks add command -label [expr {$app in $pinned ? "Открепить от панели" : "Закрепить на панели"}] -command [list pin $app]
    }
    if {[.tasks index end] ne "none"} {
        update idletasks
        tk_popup .tasks $x [expr {$y-[winfo reqheight .tasks]-10}]
    }
}
proc panelPress {app x} {set ::dragApp $app; set ::dragX $x}
proc panelRelease {app x y} {
    global dragApp dragX taskRects order
    if {![info exists dragApp] || $dragApp ne $app} return
    unset dragApp
    if {abs($x-$dragX)<6} {appClick $app $x $y; return}
    foreach {other left} $taskRects {
        if {$x>=$left && $x<$left+46 && $other ne $app} {
            set remaining [lsearch -all -inline -not -exact $order $app]
            set pos [lsearch -exact $remaining $other]
            if {$x>$dragX} {incr pos}
            if {[savePrefs order [linsert $remaining $pos $app]]} {drawPanel}
            break
        }
    }
}
proc trayButton {tag x icon cmd} {
    set c .bar.c
    $c create rectangle [expr {$x-19}] 6 [expr {$x+19}] 47 -fill $::barcolor -outline {} -tags $tag
    $c create image $x 25 -image icon_$icon -tags $tag
}
proc panelTarget {x} {
    global sw taskRects startX
    if {$x>=8 && $x<151} {return @spaces}
    if {$x>=$startX && $x<$startX+46} {return @start}
    foreach {app left} $taskRects {if {$x>=$left && $x<$left+46} {return $app}}
    if {$x>=$sw-250 && $x<$sw-208} {return @quick}
    if {$x>=$sw-207 && $x<$sw-160} {return @layout}
    if {$x>=$sw-158 && $x<$sw-114} {return @notices}
    if {$x>=$sw-111} {return @calendar}
    return ""
}
proc panelUp {x y} {
    if {![info exists ::dragApp]} return
    set target $::dragApp
    if {![string match @* $target] && $target ne ""} {panelRelease $target $x $y; return}
    unset ::dragApp
    if {$target ne [panelTarget $x]} return
    switch -- $target {
        @spaces - @calendar - @start - @notices {toggle [string range $target 1 end]}
        @quick {launch settings}
        @layout {switchLayout}
    }
}
proc panelRight {x y} {
    set app [panelTarget $x]
    if {$app ne "" && ![string match @* $app]} {appMenu $app $x $y}
}
proc drawPanel {} {
    global barcolor sw ink space windows activeId pinned order taskRects layout events quiet
    set c .bar.c
    $c delete all
    $c create line 0 0 $sw 0 -fill #ffffff
    set visible {}
    foreach app [concat $order [dict keys $windows]] {
        if {($app in $pinned || [dict exists $windows $app]) && $app ni $visible} {lappend visible $app}
    }
    set left [expr {($sw-46*(1+[llength $visible]))/2}]
    set ::startX $left
    set taskRects {}
    set x [expr {$left+23}]
    $c create rectangle $left 5 [expr {$left+45}] 48 -fill $barcolor -outline {} -tags start
    trayButton start $x start {toggle start}
    incr left 46
    foreach app $visible {
        set tag "app_$app"
        set selected 0
        if {[dict exists $windows $app]} {
            foreach row [dict get $windows $app] {if {[lindex $row 0]==$activeId} {set selected 1; break}}
        }
        $c create rectangle [expr {$left+2}] 6 [expr {$left+44}] 47 -outline {} -fill [expr {$selected ? "#c9ded3" : $barcolor}] -tags $tag
        $c create image [expr {$left+23}] 25 -image [appIcon $app] -tags $tag
        if {[dict exists $windows $app]} {
            set span [expr {$selected ? 10 : 4}]
            $c create line [expr {$left+23-$span}] 47 [expr {$left+23+$span}] 47 -fill #267366 -width 3 -capstyle round -tags $tag
        }
        lappend taskRects $app $left
        incr left 46
    }
    $c create rectangle 8 4 151 50 -fill $barcolor -outline {} -tags spaces
    trayButton spaces 30 desks {toggle spaces}
    $c create text 54 27 -anchor w -text "Рабочий стол [expr {$space+1}]" -font {{DejaVu Sans} 9} -fill $ink -tags spaces
    $c create rectangle [expr {$sw-207}] 3 [expr {$sw-160}] 51 -fill $barcolor -outline {} -tags keyboard
    trayButton quick [expr {$sw-230}] settings {launch settings}
    $c create text [expr {$sw-182}] 27 -text [expr {$layout eq "ru" ? "РУС" : "ENG"}] -fill $ink -tags keyboard
    $c create rectangle [expr {$sw-158}] 3 [expr {$sw-114}] 51 -fill $barcolor -outline {} -tags bell
    trayButton bell [expr {$sw-136}] bell {toggle notices}
    if {[llength $events] && !$quiet} {$c create oval [expr {$sw-129}] 10 [expr {$sw-123}] 16 -fill #2d8072 -outline {} -tags bell}
    $c create rectangle [expr {$sw-111}] 3 $sw 51 -fill $barcolor -outline {} -tags clock
    set now [clock seconds]
    $c create text [expr {$sw-16}] 17 -anchor e -text [clock format $now -format %H:%M] -fill $ink -tags clock
    $c create text [expr {$sw-16}] 36 -anchor e -text [clock format $now -format %d.%m.%Y] -font {{DejaVu Sans} 9} -fill #52716b -tags clock
}
proc clockTick {} {drawPanel; after [expr {(60-[clock seconds]%60)*1000}] clockTick}
proc switchLayout {} {
    exec sever-layout toggle
}
proc layoutEvent {ch} {
    if {[eof $ch]} {catch {close $ch}; after 1000 watchLayout; return}
    while {[gets $ch current]>=0} {
        if {$current in {us ru} && $current ne $::layout} {
            savePrefs layout $current
            set ::layout $current
            drawPanel
        }
    }
}
proc watchLayout {} {
    set ch [open {|sever-layout watch} r]
    fconfigure $ch -blocking 0 -buffering line
    fileevent $ch readable [list layoutEvent $ch]
}
source /etc/sever/panels.tcl
set homeOnDisk [expr {[readFirst /run/sever/home-mode] eq "disk"}]
toplevel .reserve
wm title .reserve SeverPanel
wm attributes .reserve -type dock
wm geometry .reserve 1x1+0+[expr {$sh-1}]
toplevel .bar
wm title .bar SeverTaskbar
wm overrideredirect .bar 1
wm geometry .bar ${sw}x${barH}+0+[expr {$sh-$barH}]
canvas .bar.c -bd 0 -highlightthickness 0 -bg $barcolor
pack .bar.c -fill both -expand 1
bind .bar.c <ButtonPress-1> {panelPress [panelTarget %X] %X}
bind .bar.c <ButtonRelease-1> {panelUp %X %Y}
bind .bar.c <ButtonPress-3> {panelRight %X %Y}
proc reservePanel {} {
    global sw barH
    catch {exec wmctrl -r SeverPanel -b add,sticky}
    catch {exec xprop -name SeverPanel -f _NET_WM_STRUT 32c -set _NET_WM_STRUT "0, 0, 0, $barH"}
    catch {exec xprop -name SeverPanel -f _NET_WM_STRUT_PARTIAL 32c -set _NET_WM_STRUT_PARTIAL "0, 0, 0, $barH, 0, 0, 0, 0, 0, 0, 0, [expr {$sw-1}]"}
    raise .bar
}
proc readControl {ch} {
    while {[gets $ch record]>=0} {
        lassign [split $record "\t"] cmd message target path
        switch -- $cmd {
            menu {toggle start}
            files - terminal - settings {launch $cmd}
            calendar {toggle calendar}
            notifications {toggle notices}
            layout {switchLayout}
            power {powerPrompt 11}
            restart {powerPrompt 12}
            notify {notify $message $target $path}
        }
    }
}
set fifo /run/sever/control
if {![file exists $fifo]} {exec mkfifo -m 600 $fifo}
set control [open $fifo r+]
fconfigure $control -blocking 0 -buffering line -encoding utf-8
fileevent $control readable [list readControl $control]
exec setxkbmap -layout us,ru -option {} -option grp:alt_shift_toggle
exec sever-layout $layout
watchLayout
update idletasks
lower .
after 300 reservePanel
clockTick
watchWM
after 350 collectWindows
after 600 {
    set storage [homeStorage]
    if {$storage ne "disk"} {notify [storageMessage $storage] settings "" 1}
}
catch {set log [open /dev/ttyS0 w]; try {puts $log "SEVER desktop ready"} finally {close $log}}
