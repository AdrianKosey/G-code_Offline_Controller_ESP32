#include "gcode_job_runner.h"

GCodeJobRunner::GCodeJobRunner(GrblController& grbl) : grbl(grbl) {}

void GCodeJobRunner::closeFile()
{
    if (file)
    {
        file->close();
        delete file;
        file = nullptr;
    }
}

void GCodeJobRunner::completeJob()
{
    state = JobState::Completed;
    closeFile();
    frozenElapsedSeconds = getElapsedSeconds();
    timeFrozen = true;
}

void GCodeJobRunner::failRead()
{
    // A missing USB drive must never be interpreted as end-of-file.  Hold
    // GRBL before reporting the error; the job can then be reloaded safely.
    Serial.println("G-code read failed before end of file");
    grbl.feedHold();
    closeFile();
    state = JobState::Error;
    frozenElapsedSeconds = getElapsedSeconds();
    timeFrozen = true;
}

bool GCodeJobRunner::load(IStorageDriver& storageDriver, const String& path, uint32_t newTotalLines)
{
    closeFile();

    driver = &storageDriver;
    currentPath = path;

    file = driver->openRead(path);
    if (!file || !file->isValid())
    {
        state = JobState::Error;
        return false;
    }

    totalLines = newTotalLines;
    currentLine = 0;
    waitingForOk = false;
    programEndPending = false;
    state = JobState::Loaded;
    return true;
}

void GCodeJobRunner::start()
{
    if (state != JobState::Loaded && state != JobState::Completed)
        return;

    closeFile();
    file = driver->openRead(currentPath);

    if (!file || !file->isValid())
    {
        if (file)
        {
            file->close();
            delete file;
            file = nullptr;
        }
        state = JobState::Error;
        return;
    }

    currentLine = 0;
    waitingForOk = false;
    programEndPending = false;
    parser.reset();
    state = JobState::Running;

    jobStartedAt = millis();
    pausedAccumulated = 0;
    timeFrozen = false;
}

void GCodeJobRunner::pause()
{
    if (state != JobState::Running) return;
    grbl.feedHold();
    state = JobState::Paused;

    pauseStartedAt = millis();
}

void GCodeJobRunner::resume()
{
    if (state != JobState::Paused) return;
    grbl.cycleStart();
    state = JobState::Running;

    pausedAccumulated += millis() - pauseStartedAt;
}

void GCodeJobRunner::stop()
{
    if (state != JobState::Running && state != JobState::Paused) return;

    grbl.softReset();
    closeFile();

    state = JobState::Idle;
    currentLine = 0;

    frozenElapsedSeconds = getElapsedSeconds();
    timeFrozen = true;
}

JobState GCodeJobRunner::getState() const { return state; }
uint32_t GCodeJobRunner::getCurrentLine() const { return currentLine; }
uint32_t GCodeJobRunner::getTotalLines() const { return totalLines; }

size_t GCodeJobRunner::getFilePosition() const {
    return file ? file->position() : 0;
}

size_t GCodeJobRunner::getFileSize() const {
    return file ? file->size() : 0;
}

unsigned long GCodeJobRunner::getElapsedSeconds() const
{
    if (timeFrozen)
        return frozenElapsedSeconds;

    if (jobStartedAt == 0)
        return 0;

    unsigned long now = (state == JobState::Paused) ? pauseStartedAt : millis();
    unsigned long elapsed = now - jobStartedAt - pausedAccumulated;

    return elapsed / 1000;
}

void GCodeJobRunner::sendNextLine()
{
    while (file && file->available())
    {
        String line = file->readStringUntil('\n');
        if (file->hasReadError())
        {
            failRead();
            return;
        }
        line.trim();
        currentLine++;

        GCodeCommand command = parser.parseLine(line);

        if (line.length() == 0 || line.startsWith(";") || line.startsWith("("))
            continue;

        grbl.sendLine(line);
        waitingForOk = true;
        if (command.isProgramEnd)
            programEndPending = true;
        return;
    }

    if (!file || file->hasReadError() || file->position() < file->size())
        failRead();
    else
        completeJob();
}

void GCodeJobRunner::resumeFrom(IStorageDriver& storageDriver, const String& path, uint32_t fromLine, uint32_t totalLinesParam)
{
    closeFile();

    driver = &storageDriver;
    currentPath = path;

    file = driver->openRead(path);
    if (!file || !file->isValid())
    {
        state = JobState::Error;
        return;
    }

    totalLines = totalLinesParam;
    currentLine = 0;
    waitingForOk = false;
    programEndPending = false;

    parser.reset();

    while (file->available() && currentLine < fromLine)
    {
        String line = file->readStringUntil('\n');
        line.trim();
        parser.parseLine(line);
        currentLine++;
    }

    if (file->hasReadError())
    {
        failRead();
        return;
    }

    state = JobState::Running;
    jobStartedAt = millis();
    pausedAccumulated = 0;
    timeFrozen = false;
}

void GCodeJobRunner::update()
{
    grbl.update();

    if (state != JobState::Running)
        return;

    if (waitingForOk)
    {
        if (!grbl.hasPendingOk())
            return;

        waitingForOk = false;

        if (programEndPending)
        {
            completeJob();
            return;
        }
    }

    sendNextLine();
}
