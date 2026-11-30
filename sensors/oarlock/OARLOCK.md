# Oarlock

```echo 'alias pio="$HOME/.platformio/penv/bin/pio"' >> ~/.zshrc```

```cd sensors/oarlock```

```pio run```

```pio run -t upload```

```pio device monitor```

readings are negative -> check code for LOW / HIGH
no dynamic windows on Y axis -> use consistent values


Measure real time boat acceleration by taking imu readings with angle, calculate exact linear displacement / acceleration