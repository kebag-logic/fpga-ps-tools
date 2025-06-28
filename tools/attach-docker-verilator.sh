#!/bin/bash


if [ ! "$( docker container inspect -f '{{.State.Status}}' kl-container-builder )" = "running" ]; then 
	echo "Container not running"
	echo "Starting it ..."
	docker start kl-container-builder
fi

echo "Attaching to the container"
docker attach kl-container-builder
