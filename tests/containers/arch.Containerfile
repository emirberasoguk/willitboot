# Build tools, plus /old: an Arch system as it was on OLD_DATE that is about to be updated to
# NEW_DATE. Both come from the Arch archive, so every run sees the same kernel update. Only the
# package databases are kept, which is all that the simulation and pacman's own answer need.
FROM docker.io/library/archlinux:latest
ARG OLD_DATE=2026/11/20
RUN pacman -Syu --noconfirm --needed base-devel clang cmake ninja shellcheck
ARG NEW_DATE=2026/12/20
RUN mkdir -p /old/etc /old/var/lib/pacman /old/hooks /tmp/pkg; \
    config() { \
      printf '[options]\nArchitecture = auto\nSigLevel = Never\n'; \
      for repo in core extra; do \
        printf '[%s]\nServer = https://archive.archlinux.org/repos/%s/$repo/os/$arch\n' "$repo" "$1"; \
      done; \
    }; \
    old() { pacman --config /old/etc/pacman.conf --root /old --dbpath /old/var/lib/pacman \
              --cachedir /tmp/pkg --hookdir /old/hooks --noconfirm "$@"; }; \
    config "$OLD_DATE" > /old/etc/pacman.conf; \
    for try in 1 2 3; do \
      old -Sy --dbonly --noscriptlet linux linux-headers linux-lts linux-lts-headers \
        nvidia-open nvidia-open-lts mkinitcpio grub && break; \
      sleep 5; \
    done; \
    config "$NEW_DATE" > /old/etc/pacman.conf; \
    old -Syy && rm -rf /tmp/pkg/* && old -Q linux nvidia-open
# The file lists tell which kernel a module package is really for.
RUN pacman --config /old/etc/pacman.conf --root /old --dbpath /old/var/lib/pacman -Fy
