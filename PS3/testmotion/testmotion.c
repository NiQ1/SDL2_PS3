/*
  testmotion: checks the controller's accelerometer through SDL's game
  controller sensor functions.

  Hold the controller in each pose and press Cross; the screen color shows
  the pose:
    green   level, buttons up
    blue    tilted so the right side points down
    red     tilted so the far end (with the L and R buttons) points up
    yellow  upside down, buttons facing the floor
  At each press the test logs the average reading over the last half
  second, in m/s^2. SDL expects about 9.8 on the axis pointing up: +Y when
  level, -X with the right side down, -Z with the far end up, -Y upside
  down.

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely.
*/
#include "SDL.h"

#define AVERAGE_MS 500
#define MAX_SAMPLES 512
#define TEST_DURATION_MS 180000

typedef struct Sample
{
    Uint64 time;
    float data[3];
} Sample;

static const struct
{
    const char *name;
    Uint8 r, g, b;
    float expected[3];
} poses[] = {
    { "level", 0, 160, 0, { 0.0f, SDL_STANDARD_GRAVITY, 0.0f } },
    { "right side down", 0, 0, 200, { -SDL_STANDARD_GRAVITY, 0.0f, 0.0f } },
    { "far end up", 200, 0, 0, { 0.0f, 0.0f, -SDL_STANDARD_GRAVITY } },
    { "upside down", 200, 200, 0, { 0.0f, -SDL_STANDARD_GRAVITY, 0.0f } },
};

int main(int argc, char *argv[])
{
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_GameController *controller = NULL;
    Sample samples[MAX_SAMPLES];
    int nsamples = 0, next = 0, pose = 0, failures = 0, total_samples = 0;
    Uint64 start, first_sample = 0;

    (void)argc;
    (void)argv;
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) < 0) {
        SDL_Log("MOTION SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    window = SDL_CreateWindow("testmotion", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, 1280, 720, 0);
    renderer = window ? SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC) : NULL;
    if (!renderer) {
        SDL_Log("MOTION setup failed: %s", SDL_GetError());
        return 1;
    }
    SDL_Log("MOTION ready: press the PS button, then follow the colors");

    start = SDL_GetTicks64();
    while (pose < (int)SDL_arraysize(poses) && SDL_GetTicks64() - start < TEST_DURATION_MS) {
        SDL_Event event;

        while (SDL_PollEvent(&event)) {
            switch (event.type) {
            case SDL_CONTROLLERDEVICEADDED:
                if (!controller) {
                    controller = SDL_GameControllerOpen(event.cdevice.which);
                    if (controller) {
                        const SDL_bool has = SDL_GameControllerHasSensor(controller, SDL_SENSOR_ACCEL);
                        SDL_Log("MOTION opened %s, accelerometer %s, gyroscope %s, rate %.0f Hz",
                                SDL_GameControllerName(controller), has ? "yes" : "no",
                                SDL_GameControllerHasSensor(controller, SDL_SENSOR_GYRO) ? "yes" : "no",
                                SDL_GameControllerGetSensorDataRate(controller, SDL_SENSOR_ACCEL));
                        if (!has || SDL_GameControllerSetSensorEnabled(controller, SDL_SENSOR_ACCEL, SDL_TRUE) < 0) {
                            SDL_Log("MOTION FAILED to enable the accelerometer: %s", SDL_GetError());
                            ++failures;
                        }
                    }
                }
                break;
            case SDL_CONTROLLERSENSORUPDATE:
                if (event.csensor.sensor == SDL_SENSOR_ACCEL) {
                    Sample *sample = &samples[next];
                    sample->time = SDL_GetTicks64();
                    SDL_memcpy(sample->data, event.csensor.data, sizeof(sample->data));
                    next = (next + 1) % MAX_SAMPLES;
                    nsamples = SDL_min(nsamples + 1, MAX_SAMPLES);
                    if (total_samples++ == 0) {
                        first_sample = sample->time;
                    }
                }
                break;
            case SDL_CONTROLLERBUTTONDOWN:
                if (event.cbutton.button == SDL_CONTROLLER_BUTTON_A) {
                    const Uint64 now = SDL_GetTicks64();
                    float sum[3] = { 0.0f, 0.0f, 0.0f };
                    int i, j, count = 0;
                    SDL_bool ok = SDL_TRUE;

                    for (i = 0; i < nsamples; ++i) {
                        if (now - samples[i].time <= AVERAGE_MS) {
                            for (j = 0; j < 3; ++j) {
                                sum[j] += samples[i].data[j];
                            }
                            ++count;
                        }
                    }
                    if (count == 0) {
                        SDL_Log("MOTION FAILED %s: no readings", poses[pose].name);
                        ++failures;
                    } else {
                        for (j = 0; j < 3; ++j) {
                            sum[j] /= count;
                            /* Within 2.5 m/s^2: the pose is held by hand */
                            if (SDL_fabs(sum[j] - poses[pose].expected[j]) > 2.5) {
                                ok = SDL_FALSE;
                            }
                        }
                        SDL_Log("MOTION %s %-16s x %6.2f  y %6.2f  z %6.2f  (%d readings)",
                                ok ? "ok    " : "FAILED", poses[pose].name, sum[0], sum[1], sum[2], count);
                        if (!ok) {
                            ++failures;
                        }
                    }
                    ++pose;
                }
                break;
            default:
                break;
            }
        }

        if (pose < (int)SDL_arraysize(poses)) {
            SDL_SetRenderDrawColor(renderer, poses[pose].r, poses[pose].g, poses[pose].b, 255);
        }
        SDL_RenderClear(renderer);
        SDL_RenderPresent(renderer);
    }

    if (total_samples > 1) {
        SDL_Log("MOTION %d readings, %.0f a second", total_samples,
                (total_samples - 1) * 1000.0 / (double)(SDL_GetTicks64() - first_sample));
    }
    if (controller) {
        SDL_Log("MOTION disable: %s", SDL_GameControllerSetSensorEnabled(controller, SDL_SENSOR_ACCEL, SDL_FALSE) == 0 ? "ok" : SDL_GetError());
        SDL_GameControllerClose(controller);
    } else {
        SDL_Log("MOTION FAILED: no controller");
        ++failures;
    }
    SDL_Log("MOTION %d failures", failures);
    SDL_Log("MOTION done");
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
