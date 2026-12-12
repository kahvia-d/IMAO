#pragma once
#include <Windows.h>
#include <opencv2/opencv.hpp>
#include <memory>
class BitBltCapture
{
	public:
		BitBltCapture(HWND hwnd);
		enum class Mode { AllowBitBlt, PrintWindowOnly };
		bool GetSnapshot_PrintWindow(cv::Mat& snapshot, Mode mode = Mode::AllowBitBlt);
	private:
		 struct State;
		 HWND hwnd;
		 std::shared_ptr<State> state;
};

