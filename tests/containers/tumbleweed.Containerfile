FROM registry.opensuse.org/opensuse/tumbleweed
RUN for try in 1 2 3; do \
      zypper --non-interactive install --no-recommends \
        git tar gzip gcc-c++ clang cmake ninja libsolv-devel ShellCheck rpm-build && exit 0; \
      sleep 20; \
    done; exit 1
