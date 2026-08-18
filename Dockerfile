# =============================================================================
# patch-validator reproduce Dockerfile
#
# Usage:
#   git clone --recursive git@github.com:cssl-unist/patch-validator.git
#   cd patch-validator
#   docker build -t patch-validator .
#   docker run --rm -it patch-validator        # runs ./run_demo at the end
# =============================================================================

# -----------------------------------------------------------------------------
# 1. Install ubuntu and default packages
# -----------------------------------------------------------------------------
FROM        ubuntu:18.04

# Prevent interactive apt prompts (tzdata, etc.)
ENV         DEBIAN_FRONTEND=noninteractive
ENV         TZ=Asia/Seoul

RUN         apt update && apt-get update
RUN         apt-get install -y sudo

# -----------------------------------------------------------------------------
# Set root passwd and add user (keep original Dockerfile flow)
# -----------------------------------------------------------------------------
RUN         adduser --disabled-password --gecos '' host
RUN         usermod -aG sudo host
RUN         echo 'host:host' | chpasswd
# Grant NOPASSWD sudo to the host user for non-interactive builds
RUN         echo 'host ALL=(ALL) NOPASSWD:ALL' >> /etc/sudoers

# -----------------------------------------------------------------------------
# Default editors / tools + vim config (keep original Dockerfile flow)
# -----------------------------------------------------------------------------
RUN         apt update && apt-get update
RUN         apt-get install -y git vim neovim
RUN         mkdir -p /home/host/.config/nvim
RUN         echo "set runtimepath+=~/.vim,~/.vim/after" >  /home/host/.config/nvim/init.vim
RUN         echo "set packpath+=~/.vim"                 >> /home/host/.config/nvim/init.vim
RUN         echo "source ~/.vimrc"                      >> /home/host/.config/nvim/init.vim
RUN         echo "set nu"                               >  /home/host/.vimrc
RUN         echo "set ts=4"                             >> /home/host/.vimrc
RUN         echo "alias ls='ls --color=auto --group-directories'" >> /home/host/.bashrc

# -----------------------------------------------------------------------------
# 2. Install all required system packages at once (root layer, cache-friendly)
#    - Consolidates the scattered apt-get install calls from the original scripts
# -----------------------------------------------------------------------------
RUN         apt-get update && apt-get install -y \
                # Common build tools
                cmake build-essential pkg-config wget ca-certificates \
                # clang / llvm (main build uses clang-6.0 / clang++-6.0)
                clang clang-6.0 llvm llvm-dev libclang-dev \
                # klee-uclibc
                libncurses5-dev libncursesw5-dev \
                # klee (z3 is installed via pip instead of apt, so only keep libz3-dev)
                libz3-dev libgoogle-perftools-dev libsqlite3-dev zlib1g-dev \
                # main
                libboost-all-dev libjsoncpp-dev \
                # Demo / runtime dependency libraries
                libjpeg-dev libjbig-dev \
                # nasm / ffmpeg-family demo dependency libraries
                nasm libfreetype6-dev libva-dev libass-dev libavutil-dev \
                # autotools (for autogen.sh / autoreconf)
                m4 libtool autoconf automake autogen \
                # coreutils bootstrap dependencies (./bootstrap)
                autopoint bison gettext gperf rsync \
                # binutils/gdb demo build dependencies (makeinfo, readline)
                texinfo libreadline-dev \
                # Audio/codec-family demo dependency libraries
                libasound2-dev libflac-dev libogg-dev libvorbis-dev \
                libopus-dev libmp3lame-dev libmpg123-dev liblzma-dev \
                # (bear is built from source, not apt: see 2-2 below)
                # python (py3 + py2)
                python3-pip python-pip \
            && rm -rf /var/lib/apt/lists/*

# -----------------------------------------------------------------------------
# 2-1. Install z3 via pip instead of apt
# -----------------------------------------------------------------------------
RUN         python3 -m pip install --upgrade pip && pip3 install z3-solver

# -----------------------------------------------------------------------------
# 2-2. Build bear 2.4.4 from source (the apt package installs to /usr/bin/bear,
#      but the demo scripts hardcode /usr/local/bin/bear, so a source build is needed)
#    - Install rizsotto/Bear 2.4.4 to /usr/local via CMake
#    - Outputs: /usr/local/bin/bear, /usr/local/lib/bear/libear.so
# -----------------------------------------------------------------------------
RUN         mkdir -p /home/host/tools && cd /home/host/tools \
            && git clone https://github.com/rizsotto/Bear.git \
            && cd Bear && git checkout 2.4.4 \
            && mkdir build && cd build \
            && cmake .. -DCMAKE_INSTALL_PREFIX=/usr/local \
            && make all && make install

# -----------------------------------------------------------------------------
# 3. Copy source and set ownership
#    - Copy the build context (current patch-validator repo) to /home/host/patch-validator
# -----------------------------------------------------------------------------
COPY        . /home/host/patch-validator
RUN         chown -R host:host /home/host

# -----------------------------------------------------------------------------
# 4. Switch to the host user and compile the source
# -----------------------------------------------------------------------------
USER        host
WORKDIR     /home/host/patch-validator

# Add ~/.local/bin to PATH (for wllvm, etc. installed via pip --user)
ENV         PATH=/home/host/.local/bin:$PATH
# Append PATH export to the end of .bashrc (so it also applies in interactive shells)
RUN         echo 'export PATH=$PATH:~/.local/bin' >> /home/host/.bashrc

# -----------------------------------------------------------------------------
# 4-1. Download clang+llvm 12.0.1 prebuilt (/home/host/tools/llvm)
# -----------------------------------------------------------------------------
RUN         mkdir -p /home/host/tools && cd /home/host/tools \
            && wget https://github.com/llvm/llvm-project/releases/download/llvmorg-12.0.1/clang+llvm-12.0.1-x86_64-linux-gnu-ubuntu-16.04.tar.xz \
            && tar xf clang+llvm-12.0.1-x86_64-linux-gnu-ubuntu-16.04.tar.xz \
            && rm -f clang+llvm-12.0.1-x86_64-linux-gnu-ubuntu-16.04.tar.xz \
            && mv clang+llvm-12.0.1-x86_64-linux-gnu-ubuntu-* llvm

# -----------------------------------------------------------------------------
# 4-2. Configure demo project builds (regenerate autotools)
# -----------------------------------------------------------------------------
RUN         cd /home/host/patch-validator/demo/TIF002_LB2/project && chmod +x autogen.sh && ./autogen.sh
RUN         cd /home/host/patch-validator/demo/TIF006_LB4/project && chmod +x autogen.sh && ./autogen.sh
RUN         cd /home/host/patch-validator/demo/libjpeg-15232/project && autoreconf -fiv
# NOTE: coreutils ./bootstrap is run at runtime (see demo/coreutils-19784/project_config.sh),
# not at build time, so it is intentionally not invoked here.

RUN         chmod +x build_patch_validator.sh && ./build_patch_validator.sh

# -----------------------------------------------------------------------------
# 5. Run the demo when the container starts
#    - Apply setup.sh environment variables, then run ./run_demo
# -----------------------------------------------------------------------------
#CMD         ["/bin/bash", "-lc", "source setup.sh && ./run_demo"]
CMD ["/bin/bash", "-lc", "source setup.sh && ./run_demo; exec /bin/bash"]


