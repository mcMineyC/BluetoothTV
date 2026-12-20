#!/bin/sh
# Run a command on the Apple TV over SSH:  tools/atv.sh <ip> '<command>'
# (copied from JellyfinTV/tools/atv.sh)
# Blackb0x default login is root / alpine; override with ATV_PASSWORD.
# The box runs an old OpenSSH, so legacy key algorithms have to be re-enabled.
# stdout carries only the remote command's output, so binary files can be
# pulled with:  tools/atv.sh <ip> "cat /some/file" > local_file
IP="$1"; shift
[ -n "$IP" ] || { echo "usage: $0 <ip> [command]" >&2; exit 1; }
ASK="$(mktemp)"; trap 'rm -f "$ASK"' EXIT
printf '#!/bin/sh\necho "%s"\n' "${ATV_PASSWORD:-alpine}" > "$ASK"; chmod 700 "$ASK"
SSH_ASKPASS="$ASK" SSH_ASKPASS_REQUIRE=force ssh \
  -o HostKeyAlgorithms=+ssh-rsa -o PubkeyAcceptedAlgorithms=+ssh-rsa \
  -o KexAlgorithms=+diffie-hellman-group1-sha1,diffie-hellman-group14-sha1 \
  -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR \
  -o PreferredAuthentications=password,keyboard-interactive -o ConnectTimeout=10 \
  "root@$IP" "$@"
