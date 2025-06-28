FROM ubuntu:24.04

# Update the package list and install prerequisites
RUN apt-get update && apt-get install -y --no-install-recommends \
	gawk wget git diffstat unzip texinfo gcc build-essential chrpath socat \
	cpio python3 python3-pip python3-pexpect xz-utils debianutils \
	iputils-ping python3-git python3-jinja2 libegl1 libglx-mesa0 libsdl1.2-dev \
	pylint xterm python3-subunit mesa-common-dev zstd liblz4-tool \
	make python3-pip inkscape texlive-latex-extra repo openssh-client vim nano \
	less tree

RUN groupadd -g 1000 -o kl-dev
RUN useradd -m -u 1000 -g 1000 -o kl-dev
RUN usermod -aG ubuntu kl-dev
USER kl-dev
WORKDIR /home/kl-dev/
