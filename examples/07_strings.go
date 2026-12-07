package main

import "fmt"

func repeat(s string, n int) string {
	r := ""
	for i := 0; i < n; i++ {
		r += s
	}
	return r
}

func main() {
	name := "Go"
	greeting := "Hello, " + name + "!"
	fmt.Println(greeting, len(greeting))
	fmt.Println(repeat("ab", 3))
	fmt.Println("apple" < "banana", "abc" == "ab"+"c", "x" != "x")

	var empty string
	fmt.Println(len(empty), empty == "")
	fmt.Println("tab:\tquote:\" backslash:\\")
}
