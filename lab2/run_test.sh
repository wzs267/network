#!/bin/bash
# Run in WSL
cd /mnt/d/1大三上/计算机网络/lab2

echo "Starting receiver..."
./receiver 8080 11.jpg 10240 0.0 &
RECEIVER_PID=$!

sleep 2

echo "Starting sender..."
./sender 127.0.0.1 8080 ./testData/1.jpg 10240 0.0

wait $RECEIVER_PID

if cmp -s ./testData/sample_1MB.txt 11.jpg; then
    echo "SUCCESS: Files match!"
else
    echo "FAILED: Files do not match"
fi
