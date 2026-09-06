# Distributed Julia Set Renderer

Распределённая система рендеринга фрактала Джулиа на C++. Картинка делится на тайлы, каждый тайл считается отдельным воркером параллельно.

Протокол — бинарный поверх TCP, написан с нуля по типу AMQP. Брокер, продюсер, воркеры и коллектор — отдельные контейнеры.

В .env задаются параметры фрактала — разрешение, количество тайлов, итерации. За счёт них увеличивается нагрузка на CPU.

## Запуск

```
docker-compose up --build
```

Результат появится в output/fractal.png

## Масштабирование воркеров

```
docker-compose up --build --scale worker=2
docker-compose up --build --scale worker=4
docker-compose up --build --scale worker=8
```

Узнать сколько логических CPU доступно WSL:
```
wsl cat /proc/cpuinfo | grep processor | wc -l
```

## Порты

- 5672  — broker (протокол)
- 9100  — broker metrics
- 9101  — worker metrics
- 9091  — pushgateway (метрики воркеров после завершения)
- 9200  — node-exporter (CPU хоста)
- 9102  — collector metrics
- 9090  — prometheus (http://localhost:9090)
- 3000  — grafana (http://localhost:3000)

## Структура

```
broker/      очередь задач и результатов, балансировка нагрузки
producer/    генерирует случайный параметр c, нарезает картинку на тайлы
worker/      берёт тайл, считает Julia Set попиксельно, возвращает RGB
collector/   склеивает тайлы в итоговый PNG
common/      бинарный протокол (типы фреймов, сериализация)
monitoring/  конфиги prometheus, grafana, pushgateway, node-exporter
```

## Мониторинг

- Grafana показывает CPU хоста, плитки по каждому воркеру, очереди брокера
- Pushgateway хранит метрики воркеров после их завершения
- node-exporter собирает CPU метрики хоста
<img width="1280" height="633" alt="Grafana" src="https://github.com/user-attachments/assets/6aba3f76-5aa3-4213-b6c2-20b436c5e358" />


## Сгенерировать новый фрактал

```
# первый раз - поднять всё и собрать образы
docker-compose up --build --scale worker=4

# повторный запуск новой картинки без пересборки
docker-compose start producer collector
docker-compose up --scale worker=4 --no-recreate worker
```
* когда все заработает - поднять в .env качество картинки до 4К (увел. колво итераций -> плиток)
