#!/bin/bash

SCRIPT=$(realpath -s "$0")
SCRIPTPATH=$(dirname "$SCRIPT")
DOCK_CONTAINER_NAME=kl-container-builder

# build image
cd $SCRIPTPATH

if [ -z "$(docker images -q kl/builder-sandbox:latest 2> /dev/null)" ]; then
	echo "Docker image kl/builder-sandbox:latest does not exists..."
	echo "Creating it..."
	docker build -t kl/builder-sandbox . 
fi

if [ ! "$(docker ps -q -f name=$DOCK_CONTAINER_NAME  2> /dev/null)" ]; then
	docker create -it --name $DOCK_CONTAINER_NAME  \
		--volume $SCRIPTPATH/..:/home/kl-dev/ \
		--user kl-dev kl/builder-sandbox:latest /bin/bash
fi
