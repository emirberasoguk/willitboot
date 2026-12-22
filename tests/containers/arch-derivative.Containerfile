# The Arch container with /old replaced by a system that uses another distribution's repositories.
# What differs between them is the packages; libalpm is the same.
FROM localhost/willitboot-arch
ARG NAME
ARG PACKAGES
RUN rm -r /old
COPY repos/$NAME.conf /old/etc/pacman.conf
COPY make-old-root.sh /
RUN /make-old-root.sh $PACKAGES
