# sscloud(2순위) 노드에서 리스너를 컨테이너로 띄울 때 쓴다 (라즈베리파이는 systemd — rpi/systemd/sspi-listener.service)
FROM python:3.11-alpine

WORKDIR /app

COPY requirements.txt .
RUN pip install --no-cache-dir -r requirements.txt

COPY uplink_listener.py discord_panel.py ./

CMD ["python", "-u", "uplink_listener.py"]
