FROM python:3.12-slim
WORKDIR /app
COPY requirements.txt .
RUN pip install --no-cache-dir -r requirements.txt
COPY pms_usb.py .
CMD ["python", "-u", "pms_usb.py"]
