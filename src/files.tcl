package require Tk
tk appname SeverFiles
wm title . "Файлы"
wm minsize . 460 290
wm geometry . 620x410+80+88
option add *Font {{DejaVu Sans} 10}
set base #f6f8f5
set dark #1b3b40
. configure -background $base
ttk::style theme use clam
ttk::style configure Treeview -rowheight 34 -font {{DejaVu Sans} 10} -background $base -fieldbackground $base -foreground $dark
ttk::style map Treeview -background {selected #d8e9e1} -foreground {selected #183f42}
ttk::style configure Treeview.Heading -background #e9eeea -foreground #526c69 -font {{DejaVu Sans} 9}
set dir [file normalize $env(HOME)]
set preview 0
set revealed ""
frame .top -bg $base
pack .top -side top -fill x -padx 16 -pady 12
button .top.back -text "‹  Назад" -command back -relief flat -bg #e1ece5 -fg $dark -padx 10
pack .top.back -side left
label .top.path -textvariable dir -bg $base -fg $dark -anchor w
pack .top.path -side left -padx 14 -fill x -expand 1
image create photo folder -file /share/files.png
frame .content -bg $base
pack .content -fill both -expand 1 -padx 16
ttk::treeview .content.list -columns {kind} -show {tree headings} -selectmode browse -yscrollcommand {.content.scroll set}
.content.list heading #0 -text "Имя" -anchor w
.content.list heading kind -text "Тип" -anchor w
.content.list column kind -width 110 -minwidth 70 -stretch 0
ttk::scrollbar .content.scroll -command {.content.list yview}
pack .content.scroll -side right -fill y
pack .content.list -fill both -expand 1
text .content.preview -wrap word -bg $base -fg $dark -borderwidth 0 -padx 12 -pady 8
label .status -bg $base -fg #526c69 -anchor w -padx 16 -pady 6 -textvariable status
pack .status -side bottom -fill x
proc refreshListing {{selectPath ""}} {
    global dir preview status revealed
    if {$preview} return
    if {$selectPath ne "" && [string match .* [file tail $selectPath]]} {set revealed $selectPath}
    set paths [glob -nocomplain -directory $dir *]
    if {$revealed ne "" && [file dirname $revealed] eq $dir && [file exists $revealed]} {lappend paths $revealed}
    set paths [lsort -dictionary $paths]
    set rows [.content.list children {}]
    if {$selectPath eq ""} {set selectPath [lindex [.content.list selection] 0]}
    if {$rows ne $paths} {
        set scroll [lindex [.content.list yview] 0]
        .content.list delete $rows
        foreach path $paths {
            set folder [file isdirectory $path]
            .content.list insert {} end -id $path -text "  [file tail $path]" -image [expr {$folder ? "folder" : ""}] -values [list [expr {$folder ? "Папка" : "Файл"}]]
        }
        .content.list yview moveto $scroll
    } else {
        foreach path $paths {
            set folder [file isdirectory $path]
            set kind [expr {$folder ? "Папка" : "Файл"}]
            if {[.content.list set $path kind] ne $kind} {
                .content.list item $path -image [expr {$folder ? "folder" : ""}] -values [list $kind]
            }
        }
    }
    if {![.content.list exists $selectPath] || $selectPath eq ""} {set selectPath [lindex $paths 0]}
    if {$selectPath ne ""} {.content.list selection set [list $selectPath]; .content.list focus $selectPath}
    set status "Объектов: [llength $paths]"
}
proc browse {{selectPath ""}} {
    global preview
    set preview 0
    pack forget .content.preview
    pack .content.scroll -side right -fill y
    pack .content.list -fill both -expand 1
    refreshListing $selectPath
    focus .content.list
}
proc watchDirectory {} {
    global dir preview lastDirStamp
    if {!$preview && [winfo ismapped .] && ![catch {file mtime $dir} stamp]} {
        set key [list $dir $stamp]
        if {$key ne $lastDirStamp || [clock seconds]-$stamp <= 2} {refreshListing}
        set lastDirStamp $key
    }
    after 1200 watchDirectory
}
proc openItem {} {
    global dir preview status
    set path [lindex [.content.list selection] 0]
    if {$path eq ""} return
    if {[file isdirectory $path]} {set dir [file normalize $path]; browse; return}
    if {![file isfile $path]} return
    if {[catch {set ch [open $path r]; try {fconfigure $ch -encoding utf-8; set data [read $ch 16384]} finally {close $ch}}]} {
        set status "Не удалось прочитать файл"; return
    }
    set preview 1
    pack forget .content.list .content.scroll
    pack .content.preview -fill both -expand 1
    .content.preview configure -state normal
    .content.preview delete 1.0 end
    .content.preview insert end [expr {[string first "\u0000" $data]>=0 ? "Двоичный файл" : $data}]
    .content.preview configure -state disabled
    set status [file tail $path]
    focus .content.preview
}
proc back {} {
    global dir preview
    if {!$preview} {set dir [file dirname $dir]}
    browse
}
bind .content.list <Double-1> openItem
bind .content.list <Return> {openItem; break}
bind . <BackSpace> {back; break}
bind . <F5> {refreshListing; break}
bind . <FocusIn> {if {[string equal %W .content.list]} {refreshListing}}
bind . <Escape> {if {$preview} {back} else {destroy .}}
proc newDocument {} {
    global dir
    set path [tk_getSaveFile -title "Новый документ" -initialdir $dir -initialfile "Заметка.txt" -defaultextension .txt]
    if {$path eq ""} return
    if {[catch {open $path {WRONLY CREAT EXCL}} ch]} {
        tk_messageBox -icon info -message "Выберите свободное имя и доступную папку."; return
    }
    close $ch
    set dir [file dirname $path]
    browse $path
    exec /etc/sever/severctl notify "Создан документ: [file tail $path]" files $path &
}
button .top.new -text "+ Документ" -command newDocument -bg #e1ece5 -fg $dark -relief flat -padx 9
pack .top.new -side right
browse
set lastDirStamp {}
after 1200 watchDirectory
if {[info exists env(SEVER_OPEN_FILE)] && [file isfile $env(SEVER_OPEN_FILE)]} {
    set path [file normalize $env(SEVER_OPEN_FILE)]
    set dir [file dirname $path]; browse $path
    if {[.content.list exists $path]} {openItem}
}
