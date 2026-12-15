# The locks of this checkout, sourced by runAnalysis.sh and build.sh (both run from Codes/). Two of them:
# - runAnalysis: a run of the chain, which reads and writes DataFile/ and starts processes from ../build/phistrangeanalysis
#   (one run at a time: runAnalysis.sh holds it for the whole run, build.sh while it may change that binary);
# - build: ../build itself, so that two builds never configure or compile in it at once.
#
# hold_lock <name> <wait|stop> "$@"
# Runs the script that calls it again, with its arguments, under lockf(1) on ../Logs/.<name>.lock, unless this process or the one
# that started it already holds that lock (HOLDS_LOCK_<name> in the environment); then it returns and the script goes
# on. 'wait' waits for the lock, 'stop' stops at once if it is held, saying by whom. The kernel lock goes with the
# process, so a script that dies leaves none. The one that takes the lock writes who it is (the script and its
# arguments) into the file, for that message.
hold_lock() {
    local name="$1" mode="$2"
    shift 2
    local script="$PWD/$(basename "${BASH_SOURCE[1]}")" who="$(basename "${BASH_SOURCE[1]}")${*:+ $*}"
    local var="HOLDS_LOCK_${name}" file="$PWD/../Logs/.${name}.lock"
    if [ -n "${!var}" ]; then
        # The value is the holder's 'who': the script that took the lock says so in the file, a script it started does not.
        [ "${!var}" != "$who" ] || echo "$who (pid $$), started $(date '+%F %T')" > "$file"
        return 0
    fi
    if ! command -v lockf > /dev/null; then
        echo "Error: lockf(1) not found. It comes with macOS; elsewhere these scripts cannot take their lock."
        exit 1
    fi
    mkdir -p ../Logs
    local timeout=()
    [ "$mode" = wait ] || timeout=(-t 0)
    env "$var=$who" lockf -s -k "${timeout[@]}" "$file" "$script" "$@"
    local status=$?
    # 75 is lockf's own "held" (EX_TEMPFAIL); the script it ran never exits with it, since a lock it found held is said
    # here and leaves with 1, so that a lock taken inside another is not reported as the outer one.
    if [ "$status" -eq 75 ]; then
        echo "Error: the $name lock of this checkout is held by: $(cat "$file"). Wait for it to finish."
        exit 1
    fi
    exit "$status"
}
