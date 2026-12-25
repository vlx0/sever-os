proc dismiss {} {
    set ::popup ""
    if {[winfo exists .pop]} {catch {grab release .pop}; destroy .pop}
}
proc actionButton {w title command {color #e6eee8}} {
    button $w -text $title -command $command -bg $color -fg #18373c -activebackground #d3e7da -activeforeground #18373c -relief flat -bd 0 -highlightthickness 1 -highlightbackground $color -highlightcolor #538b7d -cursor hand2 -padx 12 -pady 7 -anchor w
}
proc header {parent text} {
    label $parent.heading -text $text -font {{DejaVu Sans} 17 bold} -bg $::bg -fg $::ink -anchor w
    pack $parent.heading -fill x -pady {0 12}
}
proc setupPop {which width anchor} {
    dismiss
    set ::popup $which
    toplevel .pop -class SeverPopup -bg #a1b8ad -bd 0
    wm title .pop SeverPopup
    wm attributes .pop -type dialog -topmost 1
    wm positionfrom .pop user
    wm resizable .pop 0 0
    frame .pop.body -bg $::bg -padx 20 -pady 16
    pack .pop.body -fill both -expand 1 -padx 1 -pady 1
    bind .pop <Escape> {dismiss; break}
    bind .pop <FocusOut> {after 120 {if {[winfo exists .pop] && ![string match ".pop*" [focus -displayof .]]} {dismiss}}}
    set ::popWidth $width
    set ::popAnchor $anchor
    return .pop.body
}
proc popupFocus {widget} {
    if {![winfo exists $widget]} return
    if {![winfo viewable .pop]} {after 25 [list popupFocus $widget]; return}
    focus -force $widget
}
proc positionPop {} {
    global sw sh barH popWidth popAnchor
    if {![winfo exists .pop]} return
    update idletasks
    if {![winfo exists .pop]} return
    set h [winfo reqheight .pop]
    set x [expr {$popAnchor eq "center" ? ($sw-$popWidth)/2 : $popAnchor eq "left" ? 12 : $sw-$popWidth-12}]
    wm geometry .pop ${popWidth}x${h}+${x}+[expr {$sh-$barH-$h-10}]
    raise .pop
}
proc toggle {which} {
    if {$::popup eq $which} {dismiss; return}
    switch -- $which {
        start {startMenu}
        spaces {spacesMenu}
        calendar {calendarMenu}
        notices {noticesMenu}
    }
}
proc startMenu {} {
    global bg ink query
    reloadCatalog
    set p [setupPop start 460 center]
    header $p "Пуск"
    set query ""
    set ::page 0
    frame $p.search -bg #dce7df -padx 2 -pady 2
    pack $p.search -fill x -pady {0 12}
    label $p.search.hint -text "Поиск" -font {{DejaVu Sans} 9} -fg $::muted -bg white -padx 8
    pack $p.search.hint -side left -fill y
    entry $p.search.e -textvariable query -bg white -fg $ink -relief flat -bd 0 -highlightthickness 0 -font {{DejaVu Sans} 11}
    pack $p.search.e -side left -fill x -expand 1 -ipady 6
    label $p.label -text "Приложения" -anchor w -bg $bg -fg $::muted -font {{DejaVu Sans} 9 bold}
    pack $p.label -fill x -pady {0 6}
    set rows [expr {max(3,min(5,[dict size $::catalog]))}]
    frame $p.apps -bg $bg -height [expr {$rows*48+([dict size $::catalog]>5 ? 38 : 0)}]
    pack propagate $p.apps 0
    pack $p.apps -fill x
    frame $p.foot -bg $bg
    pack $p.foot -fill x -pady {14 0}
    label $p.foot.user -text "Север" -bg $bg -fg $::muted
    pack $p.foot.user -side left
    actionButton $p.foot.off "Выключить" {powerPrompt 11}
    pack $p.foot.off -side right
    actionButton $p.foot.restart "Перезагрузить" {powerPrompt 12} $bg
    pack $p.foot.restart -side right
    bind $p.search.e <Return> {if {[llength $::matches]} {launch [lindex $::matches [expr {5*$::page}]]}; break}
    bind $p.search.e <Down> {if {[llength $::matches]} {focus .pop.body.apps.b1}; break}
    filterMenu
    positionPop
    popupFocus $p.search.e
}
proc searchChanged {args} {
    if {$::popup eq "start" && [winfo exists .pop.body.apps]} {set ::page 0; filterMenu}
}
trace add variable ::query write searchChanged
proc filterMenu {} {
    global query matches catalog
    if {$::popup ne "start"} return
    set p .pop.body.apps
    foreach child [winfo children $p] {destroy $child}
    set matches {}
    set needle [string tolower [string trim $query]]
    dict for {key name} $catalog {
        set aliases $key
        switch -- $key {
            files {append aliases " explorer проводник папка"}
            terminal {append aliases " bash консоль"}
            settings {append aliases " настройки система"}
        }
        if {$needle ne "" && [string first $needle [string tolower "$name $aliases"]]<0} continue
        lappend matches $key
    }
    set idx 0
    foreach key [lrange $matches [expr {5*$::page}] [expr {5*$::page+4}]] {
        set name [dict get $catalog $key]
        set item $p.b[incr idx]
        actionButton $item "   $name" [list launch $key] #edf2ec
        $item configure -image [appIcon $key] -compound left -pady 6
        pack $item -fill x -pady 2
        bind $item <Button-3> [list appMenu $key %X %Y]
        bind $item <Return> [list launch $key]
    }
    if {[llength $matches]>5} {
        frame $p.pages -bg $::bg
        pack $p.pages -fill x
        if {$::page>0} {actionButton $p.pages.prev "‹ Назад" {incr ::page -1; filterMenu}; pack $p.pages.prev -side left}
        if {[llength $matches]>5*($::page+1)} {actionButton $p.pages.next "Далее ›" {incr ::page; filterMenu}; pack $p.pages.next -side right}
    }
    if {![llength $matches]} {
        label $p.empty -text "Приложения не найдены" -bg $::bg -fg $::muted
        pack $p.empty -pady 18
    }
}
proc powerPrompt {code} {
    set p [setupPop power 390 center]
    header $p [expr {$code==11 ? "Выключить Север?" : "Перезагрузить Север?"}]
    set note [storageMessage [homeStorage]]
    label $p.note -text $note -wraplength 330 -justify left -bg $::bg -fg $::muted -anchor w
    pack $p.note -fill x -pady {0 14}
    actionButton $p.yes [expr {$code==11 ? "Выключить" : "Перезагрузить"}] [list exit $code] #c5dfd0
    pack $p.yes -side left
    actionButton $p.no "Отмена" dismiss
    pack $p.no -side right
    bind $p.yes <Return> [list exit $code]
    bind $p.no <Return> {dismiss; break}
    positionPop; popupFocus $p.yes
}
proc spacesMenu {} {
    set p [setupPop spaces 238 left]
    header $p "Рабочие столы"
    foreach i {0 1} {
        actionButton $p.b$i "Рабочий стол [expr {$i+1}]" [list goSpace $i] [expr {$::space==$i ? "#c5dfd0" : "#e6eee8"}]
        pack $p.b$i -fill x -pady 2
    }
    positionPop; popupFocus .pop
}
proc goSpace {i} {dismiss; exec wmctrl -s $i}
proc calendarMenu {} {
    set p [setupPop calendar 312 right]
    set now [clock seconds]
    set month [scan [clock format $now -format %m] %d]
    set day [scan [clock format $now -format %d] %d]
    set year [clock format $now -format %Y]
    set months {Январь Февраль Март Апрель Май Июнь Июль Август Сентябрь Октябрь Ноябрь Декабрь}
    header $p "[lindex $months [expr {$month-1}]] $year"
    set first [clock scan "$year-$month-01" -format %Y-%m-%d]
    set next [clock add $first 1 month]
    set offset [expr {[clock format $first -format %u]-1}]
    set days [scan [clock format [expr {$next-1}] -format %d] %d]
    frame $p.grid -bg $::bg
    pack $p.grid -fill x
    set col 0
    foreach w {Пн Вт Ср Чт Пт Сб Вс} {
        label $p.grid.w$col -text $w -bg $::bg -fg $::muted
        grid $p.grid.w$col -row 0 -column $col -pady 3
        grid columnconfigure $p.grid $col -weight 1
        incr col
    }
    for {set d 1} {$d<=$days} {incr d} {
        set idx [expr {$offset+$d-1}]
        label $p.grid.d$d -text $d -bg [expr {$d==$day ? "#c5dfd0" : $::bg}] -fg $::ink -padx 3 -pady 3
        grid $p.grid.d$d -row [expr {$idx/7+1}] -column [expr {$idx%7}] -sticky ew
    }
    positionPop; popupFocus .pop
}
proc notify {message target path {important 0}} {
    global events quiet
    if {$message eq ""} return
    if {$target ni {files terminal settings}} {set target ""}
    set events [lrange [linsert $events 0 [list [clock format [clock seconds] -format %H:%M] $message $target $path]] 0 3]
    drawPanel
    if {$::popup eq "notices"} {noticesMenu}
    if {$quiet && !$important} return
    catch {destroy .toast}
    toplevel .toast -bg #244e50
    wm overrideredirect .toast 1
    button .toast.b -text $message -wraplength 240 -bg #244e50 -fg white -activebackground #315f60 -activeforeground white -relief flat -padx 14 -pady 12 -command [list noticeAction $target $path]
    pack .toast.b
    update idletasks
    wm geometry .toast +[expr {$::sw-[winfo reqwidth .toast]-12}]+[expr {$::sh-$::barH-[winfo reqheight .toast]-8}]
    raise .toast
    if {[info exists ::toastTimer]} {after cancel $::toastTimer}
    set ::toastTimer [after 4500 {catch {destroy .toast}}]
}
proc noticeAction {target path} {
    catch {destroy .toast}
    if {$target eq "files" && [file pathtype $path] eq "absolute" && [file isfile $path]} {
        dismiss
        exec env SEVER_OPEN_FILE=$path wish8.6 /etc/sever/files.tcl -name severfiles &
    } elseif {$target ne ""} {launch $target} else {toggle notices}
}
proc toggleQuiet {} {
    if {[savePrefs quiet [expr {!$::quiet}]]} {drawPanel; noticesMenu}
}
proc noticesMenu {} {
    set p [setupPop notices 372 right]
    header $p "Уведомления"
    if {![llength $::events]} {
        label $p.none -text "Новых уведомлений нет" -bg $::bg -fg $::muted
        pack $p.none -anchor w -pady 15
    }
    set i 0
    foreach note [lrange $::events 0 3] {
        lassign $note stamp message target path
        actionButton $p.n$i "$stamp   $message" [list noticeAction $target $path]
        $p.n$i configure -wraplength 300
        pack $p.n$i -fill x -pady 2; incr i
    }
    actionButton $p.dnd "Не беспокоить: [expr {$::quiet ? "вкл." : "выкл."}]" toggleQuiet
    pack $p.dnd -fill x -pady {10 0}
    if {$i} {actionButton $p.clear "Очистить" {set ::events {}; drawPanel; noticesMenu}; pack $p.clear -fill x -pady 2}
    positionPop; popupFocus .pop
}
proc readFirst {path} {
    if {[catch {open $path r} ch]} {return ""}
    try {return [gets $ch]} finally {close $ch}
}
proc homeStorage {} {
    if {!$::homeOnDisk} {return live}
    set f [open /proc/mounts r]
    try {
        set found 0
        while {[gets $f line]>=0} {
            lassign [split $line] device path type flags
            if {$path ne "/home"} continue
            if {"ro" in [split $flags ,]} {return readonly}
            set found 1
        }
    } finally {close $f}
    if {!$found} {return live}
    foreach format {-Pk -Pi} {
        if {![catch {exec df $format /home} report]} {
            set fields [regexp -all -inline {\S+} [lindex [split $report "\n"] end]]
            if {[lindex $fields 3] eq "0"} {return full}
        }
    }
    return disk
}
proc storageMessage {state} {
    switch -- $state {
        readonly {return "Домашний диск доступен только для чтения. Изменения записать нельзя."}
        full {return "Домашний диск заполнен. Документы доступны. Освободите место для новых файлов."}
        live {return "Временный сеанс. При выключении файлы исчезнут."}
        disk {return "Документы и настройки сохраняются на диске."}
    }
}
proc storageLabel {} {
    return [dict get {disk {виртуальный диск} readonly {только чтение} full {диск заполнен} live {временная память}} [homeStorage]]
}
proc settingsWindow {} {
    set ::storageLabel [storageLabel]
    if {[winfo exists .settings]} {wm deiconify .settings; raise .settings; focus -force .settings; return}
    toplevel .settings -bg $::bg
    wm title .settings "Параметры Севера"
    wm geometry .settings 420x380+270+125
    frame .settings.body -bg $::bg -padx 20 -pady 15
    pack .settings.body -fill both -expand 1
    set p .settings.body
    header $p "Параметры"
    set links {}
    foreach dev [glob -nocomplain /sys/class/net/*] {
        if {[file tail $dev] ne "lo"} {lappend links "[file tail $dev] · [readFirst $dev/operstate]"}
    }
    set net [expr {[llength $links] ? [join $links ", "] : "адаптер отключён"}]
    set audio [expr {[llength [glob -nocomplain /dev/snd/controlC*]] ? "устройство подключено" : "устройство отсутствует"}]
    set batt [glob -nocomplain /sys/class/power_supply/*/capacity]
    set power [expr {[llength $batt] ? "[readFirst [lindex $batt 0]]%" : "от сети"}]
    foreach {k val} [list Экран "${::sw} × ${::sh}" Сеть $net Аудио $audio Питание $power "Домашняя папка" $::storageLabel] {
        set i [llength [winfo children $p]]
        frame $p.r$i -bg $::bg
        pack $p.r$i -fill x -pady 4
        label $p.r$i.k -text $k -bg $::bg -fg $::muted
        label $p.r$i.v -text $val -bg $::bg -fg $::ink
        if {$k eq "Домашняя папка"} {$p.r$i.v configure -textvariable ::storageLabel}
        pack $p.r$i.k -side left; pack $p.r$i.v -side right
    }
    actionButton $p.layout "Сменить раскладку" switchLayout
    pack $p.layout -fill x -pady {12 3}
    actionButton $p.quiet "Центр уведомлений" {toggle notices}
    pack $p.quiet -fill x
    bind .settings <FocusIn> {set ::storageLabel [storageLabel]}
}
proc bgerror {error} {
    catch {set ch [open /dev/ttyS0 w]; try {puts $ch "SEVER UI: $::errorInfo"} finally {close $ch}}
}
