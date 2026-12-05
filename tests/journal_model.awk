# journal_model.awk - Track D. An independent model of docs/PROTOCOL.md section 3.
# Reads a journal (no torn last line) and prints the job table it describes,
# in the same format as `recovery-check dump`:
#     id|state|priority|nice|pid|exit|start|end|cmd     (pipe through LC_ALL=C sort)
# It shares no code with src/recovery.c, so the two can check each other.
BEGIN { FS = "[ ]" }                       # exactly one space between fields

$1 == "SUBMIT" && NF >= 5 && !($2 in st) {
    id = $2
    st[id] = "QUEUED"; pr[id] = $3; ni[id] = $4
    pid[id] = 0; ex[id] = 0; t0[id] = 0; t1[id] = 0
    cmd[id] = substr($0, length($1 $2 $3 $4) + 5)   # rest of line, verbatim
    next
}
$1 == "START" && NF == 4 && ($2 in st) && st[$2] == "QUEUED" {
    st[$2] = "RUNNING"; pid[$2] = $3; t0[$2] = $4; next
}
$1 == "EXIT" && NF == 4 && ($2 in st) && st[$2] == "RUNNING" {
    st[$2] = ($3 + 0 == 0) ? "DONE" : "FAILED"; ex[$2] = $3; t1[$2] = $4; next
}
$1 == "CANCEL" && NF == 3 && ($2 in st) && (st[$2] == "QUEUED" || st[$2] == "RUNNING") {
    st[$2] = "CANCELLED"; t1[$2] = $3; next
}
{ printf "journal_model: line %d not applied: %s\n", NR, $0 > "/dev/stderr" }

END {
    for (id in st)
        printf "%s|%s|%d|%d|%d|%d|%d|%d|%s\n", id, st[id], pr[id], ni[id],
               pid[id], ex[id], t0[id], t1[id], cmd[id]
}
