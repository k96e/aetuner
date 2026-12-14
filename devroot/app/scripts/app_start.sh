#!/bin/sh

#
# start app shell
#

. /app/config/fw.conf

WIFI_CONFIG_RUN_FLAG=/mnt/ram/flag_wlan_config
ROBCAT_RUN_FLAG=/mnt/ram/flag_robcat
ROBCAT=/app/bin/robcat
FACESERV=/app/bin/face_server

WEB_PATH=/app/web

$ROBCAT &

if [ -f $FACESERV ];then
    $FACESERV &
fi

while true
do
    if [ "$SW_WEB" == "y" ];then
	if [ -z "`pidof thttpd`" ];then #if thttpd crashed, run it again
	    /app/bin/thttpd -C $WEB_PATH/thttpd.conf
	fi
    fi

    sleep 1

done
