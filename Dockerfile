# ---- build stage: compile the C++ server on Linux ----
FROM gcc:13 AS build
WORKDIR /app
COPY main.cpp .
RUN g++ -std=c++17 -O2 -pthread main.cpp -o airtravel

# ---- run stage: small image with just the program + data ----
FROM debian:bookworm-slim
WORKDIR /app
COPY --from=build /app/airtravel .
COPY main.cpp .
COPY data ./data
ENV PORT=8080
EXPOSE 8080
CMD ["./airtravel"]
