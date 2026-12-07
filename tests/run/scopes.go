package main

import "fmt"

var x = 100

func main() {
	fmt.Println(x)
	x := 1
	{
		x := 2
		x++
		fmt.Println(x)
	}
	if x := 10; x > 5 {
		fmt.Println(x)
	}
	for x := 0; x < 2; x++ {
		fmt.Println("loop", x)
	}
	fmt.Println(x)
	a, b := 1, 2
	a, c := 3, 4
	fmt.Println(a, b, c)
}
