# Run only inside the temporary VM created by check_home.py --desktop.
set -eu
case "${1:-}" in desktop|damaged|full) ;; *) exit 2 ;; esac
actual_id=$(cat /sys/class/dmi/id/product_uuid)
case " ${SEVER_TEST_DMI:-} " in *" $actual_id "*) ;; *) echo "Expected an isolated test VM" >&2; exit 2 ;; esac
cd "$HOME"
grep -q '^/dev/sda /home ext4 rw' /proc/mounts

if [ "$1" = full ]; then
    grep -qx 'persistent document' 'Documents/Meeting notes.txt'
    test "$(df -Pi /home | awk 'END {print $4}')" = 0
    answer=$(echo 'puts [send SeverDesktop {homeStorage}]; exit' | wish8.6)
    test "$answer" = full
    rm inode-fill/0
    printf ok >Documents/new.txt
    echo "Files remain accessible after inode exhaustion"
    exit
fi

if [ "$1" = damaged ]; then
    values=$(echo 'puts [send SeverDesktop {list $pinned $quiet $order}]; exit' | wish8.6)
    test "$values" = '{files terminal} 0 {terminal files settings}'
    mkdir inode-fill
    wish8.6 <<'TCL'
for {set n 0} {$n < 100000} {incr n} {
    if {[catch {close [open [file join inode-fill $n] w]}]} break
}
exit
TCL
    test "$(df -Pi /home | awk 'END {print $4}')" = 0
    echo "Malformed fields recovered; inode exhaustion prepared"
    exit
fi

test "$(bash -c 'cat <(printf bash)')" = bash
test "$(printf stdin | cat /dev/stdin)" = stdin
printf '#!/usr/bin/env bash\necho script\n' >/tmp/example
chmod +x /tmp/example
test "$(/tmp/example)" = script
echo 'echo loaded > /tmp/rc-loaded' >.bashrc
severctl terminal
sleep 1
grep -qx loaded /tmp/rc-loaded
zone=$(cat /etc/timezone)
test -s "/usr/share/zoneinfo/$zone"
if [ "$zone" = Asia/Yekaterinburg ]; then
    test "$(date -d @1795905000 '+%Y-%m-%d %H:%M %z')" = '2026-11-29 03:30 +0500'
    test "$(echo 'puts [clock format 1795905000 -format {%Y-%m-%d %H:%M %z}]; exit' | wish8.6)" = '2026-11-29 03:30 +0500'
fi
mkdir -p '.local/share/applications' 'Documents/app folder'
printf '#!/bin/sh\npwd >/tmp/program-cwd\necho "$1" >/tmp/program-id\n' >/tmp/start-sample
chmod +x /tmp/start-sample
for item in 1 2 3 4; do
    printf '[Desktop Entry]\nName=Sample %s\nType=Application\nExec=/tmp/start-sample %s\nPath=/home/guest/Documents/app folder\n' "$item" "$item" >".local/share/applications/sample$item.desktop"
done
severctl files
sleep 1
wish8.6 <<'TCL'
proc expect {condition description} {
    if {![uplevel 1 [list expr $condition]]} {error $description}
}
if {[catch {
    send SeverFiles {
        set dir [file join $env(HOME) Documents]
        browse
        rename tk_getSaveFile originalSave
        proc tk_getSaveFile args {file join $::dir {Meeting notes.txt}}
        newDocument
    }
    set selected [send SeverFiles {file tail [lindex [.content.list selection] 0]}]
    expect {$selected eq "Meeting notes.txt"} "Spaced filename was not selected"
    set f [open {Documents/Meeting notes.txt} w]; puts $f {persistent document}; close $f
    exec wmctrl -xa SeverFiles.Severfiles
    after 200
    send SeverFiles {after cancel watchDirectory}
    close [open {Documents/another file.txt} w]
    expect {![send SeverFiles {.content.list exists [file join $dir {another file.txt}]}]} "Expected a stale row before F5"
    exec xdotool key F5
    after 200
    expect {[send SeverFiles {.content.list exists [file join $dir {another file.txt}]}]} "F5 did not refresh"
    file delete {Documents/another file.txt}
    send SeverFiles {watchDirectory}
    after 3000
    expect {![send SeverFiles {.content.list exists [file join $dir {another file.txt}]}]} "Listing remained stale"
    send SeverDesktop {
        startMenu; .pop.body.apps.pages.next invoke
        set entry .pop.body.search.e
        focus -force $entry
        event generate $entry <Return>
    }
    after 300
    expect {[file exists /tmp/program-cwd]} "Enter did not launch a second-page entry"
    set f [open /tmp/program-id]; set id [gets $f]; close $f
    expect {$id eq "3"} "Enter selected the wrong program"
    set f [open /tmp/program-cwd]; set cwd [gets $f]; close $f
    expect {$cwd eq [file normalize {Documents/app folder}]} "Launcher ignored Path"
    set removed [send SeverDesktop {
        pin sample3
        file delete $env(HOME)/.local/share/applications/sample3.desktop
        reloadCatalog
        appMenu sample3 512 738
        .tasks invoke end
        .tasks unpost
        catch {grab release .tasks}
        expr {"sample3" ni $pinned}
    }]
    expect {$removed} "Removed launcher could not be unpinned"
    puts CHECK_ALT_SHIFT; flush stdout
    for {set n 0} {$n<100 && [send SeverDesktop {set layout}] ne "ru"} {incr n} {after 100}
    expect {[send SeverDesktop {set layout}] eq "ru"} "Alt+Shift did not select Russian"
    send SeverDesktop {switchLayout}
    after 350
    expect {[send SeverDesktop {set layout}] eq "us"} "Panel did not select English"
    send SeverDesktop {savePrefs}
} message]} {puts stderr "DESKTOP: $message"; exit 1}
exit
TCL
mount -o remount,ro /home
wish8.6 <<'TCL'
if {[catch {
    set ok [send SeverDesktop {
        set events {}
        toggleQuiet
        powerPrompt 11
        set ok [expr {!$quiet && [homeStorage] eq "readonly" &&
                      [.pop.body.note cget -text] eq [storageMessage readonly] &&
                      [llength $events] > 0}]
        dismiss
        set ok
    }]
    if {!$ok} {error "Incorrect read-only state"}
} message]} {puts stderr $message; exit 1}
exit
TCL
mount -o remount,rw /home
wish8.6 <<'TCL'
set f [open .config/sever/panel w]
puts $f [dict create pinned \{ quiet invalid order {terminal files settings} layout us]
close $f
exit
TCL
echo "Desktop checks passed"
