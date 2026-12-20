#!/usr/bin/env bash
# Install or update an EconSpace server as a systemd service, in one step (docs/hosting.md).
#
#   sudo ./install-server.sh econspace-<version>-<codename>-linux.tar.gz [options]
#
# Options:
#   --allow NAME      put an account name on the allowlist with an invite code (repeat for each
#                     friend); the codes are printed at the end -- send each friend theirs
#   --port N          the game's TCP port for a new world (default 50800)
#   --memory SIZE     the most memory the server may use, e.g. 1G (systemd MemoryMax)
#   --cpu PERCENT     the most CPU it may use, e.g. 150% = one and a half cores (CPUQuota)
#   --no-start        install everything, start nothing
#
# What it does, and nothing else:
#   - a system user `econspace` with no shell, owning /var/lib/econspace and nothing more;
#   - the package unpacked into /opt/econspace (an older one moved aside, never deleted);
#   - a world in /var/lib/econspace/world made by `econserver init`, only if there is none;
#   - the names given with --allow added to its allowlist, each with a fresh invite code;
#   - the service unit from the package, with the limits given, enabled and (re)started;
#   - the game port allowed in ufw, if ufw is already active. It never enables ufw: on a
#     machine whose SSH is not on port 22 that would lock you out.
# Run it again with a newer package to update: the world, the accounts and the allowlist stay.
set -euo pipefail
# Everything it makes -- the world, server.json, the allowlist -- is the service user's alone.
umask 077

say() { printf '\n== %s\n' "$*"; }
die() { printf 'install-server: %s\n' "$*" >&2; exit 1; }

[ "$(id -u)" -eq 0 ] || die "run it with sudo"
[ $# -ge 1 ] || die "usage: sudo $0 <econspace-...-linux.tar.gz> [--allow NAME]... [--port N] [--memory SIZE] [--cpu PERCENT] [--no-start]"

package=$1
shift
[ -f "$package" ] || die "no such file: $package"

port=50800
memory=""
cpu=""
start=1
allow=()
while [ $# -gt 0 ]; do
    case $1 in
        --allow) [ $# -ge 2 ] || die "--allow needs a name"; allow+=("$2"); shift 2 ;;
        --port) [ $# -ge 2 ] || die "--port needs a number"; port=$2; shift 2 ;;
        --memory) [ $# -ge 2 ] || die "--memory needs a size"; memory=$2; shift 2 ;;
        --cpu) [ $# -ge 2 ] || die "--cpu needs a percentage"; cpu=$2; shift 2 ;;
        --no-start) start=0; shift ;;
        *) die "unknown option: $1" ;;
    esac
done
case $port in '' | *[!0-9]*) die "--port must be a number" ;; esac
# The values go into a unit file: only the shapes systemd expects, nothing that could add a line.
[ -z "$memory" ] || [[ $memory =~ ^[0-9]+[KMGT]?$ ]] || die "--memory is a size like 768M or 1G"
[ -z "$cpu" ] || [[ $cpu =~ ^[0-9]+%$ ]] || die "--cpu is a percentage like 150%"
# An account name as the server reads it: lower case, letters, digits, _ and -, at most 32.
for i in "${!allow[@]}"; do
    name=$(printf '%s' "${allow[$i]}" | tr '[:upper:]' '[:lower:]')
    [[ $name =~ ^[a-z0-9_-]{1,32}$ ]] || die "not an account name (a-z, 0-9, _ and -, up to 32): ${allow[$i]}"
    allow[$i]=$name
done

opt=/opt/econspace
home=/var/lib/econspace
world=$home/world
unit=/etc/systemd/system/econserver.service

say "Package"
# Compare this with the checksum on the release page before going on with an untrusted copy.
sha256sum "$package"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
tar xzf "$package" -C "$tmp" --strip-components=1
[ -x "$tmp/econserver" ] && [ -d "$tmp/data" ] || die "$package has no econserver and data/ in it"
"$tmp/econserver" --version

say "User"
if id econspace >/dev/null 2>&1; then
    echo "econspace exists"
else
    useradd --system --create-home --home-dir "$home" --shell /usr/sbin/nologin econspace
    echo "made econspace"
fi
chmod 0700 "$home"

running=0
systemctl is-active --quiet econserver 2>/dev/null && running=1
if [ $running -eq 1 ]; then
    say "Stopping the running server (it saves the world and tells the players)"
    systemctl stop econserver
fi

say "Program in $opt"
if [ -e "$opt" ]; then
    old="$opt.before-$(date -u +%Y%m%dT%H%M%SZ)"
    mv "$opt" "$old"
    echo "the previous install is kept in $old"
fi
mkdir -p "$opt"
cp -a "$tmp/." "$opt/"
chown -R root:root "$opt"
# The program is root's and readable by all (the umask above is for the world, not for it).
chmod -R u=rwX,go=rX "$opt"

say "World in $world"
if [ -e "$world/server.json" ]; then
    echo "a world is already there; it is kept as it is"
else
    sudo -u econspace "$opt/econserver" init "$world" --port "$port"
fi
# An invite code binds a name to the person it was sent to: the first login with the name needs
# it, so a name that became known cannot be claimed first by someone else. Made as the server
# makes one (`allow NAME`): ten characters from an alphabet with no look-alikes.
invites=()
for name in "${allow[@]}"; do
    line=$(sudo -u econspace awk -v n="$name" '{ sub(/#.*/, "") } $1 == n { print; exit }' \
        "$world/allowlist.txt" 2>/dev/null || true)
    if [ -n "$line" ]; then
        code=$(printf '%s\n' "$line" | awk '{ print $2 }')
        echo "$name is already on the allowlist"
    else
        code=$(LC_ALL=C tr -dc 'A-HJ-NP-Z2-9' </dev/urandom | head -c 10 || true)
        [ ${#code} -eq 10 ] || die "could not make an invite code for $name"
        printf '%s %s\n' "$name" "$code" | sudo -u econspace tee -a "$world/allowlist.txt" >/dev/null
        echo "allowed $name"
    fi
    invites+=("$name ${code:--}")
done

# sudo -u applies its own umask, so the world is closed to others here, whatever made it.
chmod -R go-rwx "$home"

say "Service"
install -m 0644 "$opt/econserver.service" "$unit"
dropin=/etc/systemd/system/econserver.service.d
# Limits are rewritten only when given: an update without --memory/--cpu keeps the old ones.
if [ -n "$memory$cpu" ]; then
    mkdir -p -m 0755 "$dropin"
    {
        echo "# Written by install-server.sh: what the server may take from the machine."
        echo "[Service]"
        [ -n "$memory" ] && echo "MemoryMax=$memory"
        [ -n "$cpu" ] && echo "CPUQuota=$cpu"
    } >"$dropin/limits.conf"
    chmod 0644 "$dropin/limits.conf"
    cat "$dropin/limits.conf"
fi
systemctl daemon-reload
systemctl enable econserver

say "Firewall"
if command -v ufw >/dev/null && ufw status | grep -q "Status: active"; then
    ufw allow "$port/tcp"
else
    echo "ufw is not active; nothing changed (open TCP $port in whatever firewall you use)"
fi

if [ $start -eq 1 ]; then
    say "Starting"
    systemctl start econserver
    sleep 5
    systemctl --no-pager --lines=15 status econserver || true
    ss -tln | grep -q ":$port " && echo "listening on TCP $port" || echo "not listening on $port yet: journalctl -u econserver"
else
    say "Not started (--no-start): sudo systemctl start econserver"
fi

if [ ${#invites[@]} -gt 0 ]; then
    echo
    echo "Invite codes (a name's first login needs its code; send each to its person):"
    for entry in "${invites[@]}"; do
        printf '  %-34s %s\n' "${entry%% *}" "${entry#* }"
    done
    echo "  Later: sudo -u econspace $opt/econserver admin $world allow NAME   (prints a code)"
fi
echo
echo "Console: sudo -u econspace $opt/econserver admin $world status"
echo "Log:     journalctl -u econserver -f"
