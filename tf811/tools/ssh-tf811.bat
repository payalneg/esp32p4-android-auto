@echo off
ssh -o StrictHostKeyChecking=yes -o UserKnownHostsFile="%USERPROFILE%\.ssh\tf811_known_hosts" -o IdentitiesOnly=yes -o KexAlgorithms=curve25519-sha256 -o HostKeyAlgorithms=ssh-ed25519 -i "%USERPROFILE%\.ssh\tf811_ed25519" root@192.168.1.26 %*
