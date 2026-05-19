#include <JuceHeader.h>
#include "Features.h"
#include "BasicPitchCNN.h"
#include <vector>
#include "test_utils.h"
#include "features_test.h"
#include "cnn_test.h"
#include "perf_test.h"
#include "notes_test.h"
#include "midi_writer_test.h"
#include "lyric_transcriber_test.h"
#include "midi_output_stream_test.h"
#include "ara_document_controller_test.h"

int main()
{
    int result = 0;

    std::cout << std::endl << "FEATURE TEST" << std::endl;
    result |= !feature_test();

    std::cout << std::endl << "CNN TEST" << std::endl;
    result |= !cnn_test();

    std::cout << std::endl << "PERF TEST" << std::endl;
    result |= !perf_test();

    std::cout << std::endl << "NOTES TEST" << std::endl;
    result |= !notes_test();

    std::cout << std::endl << "MIDI WRITER TEST" << std::endl;
    result |= !midi_writer_test();

    std::cout << std::endl << "LYRIC TRANSCRIBER TEST" << std::endl;
    result |= !lyric_transcriber_test();

    std::cout << std::endl << "MIDI OUTPUT STREAM TEST" << std::endl;
    result |= !midi_output_stream_test();

    std::cout << std::endl << "ARA DOCUMENT CONTROLLER TEST" << std::endl;
    result |= !ara_document_controller_test();

    return result;
}